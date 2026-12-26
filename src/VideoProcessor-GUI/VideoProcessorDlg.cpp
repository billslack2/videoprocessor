/*
 * Copyright(C) 2021 Dennis Fleurbaaij <mail@dennisfleurbaaij.com>
 *
 * This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 3.
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 * You should have received a copy of the GNU General Public License along with this program. If not, see < https://www.gnu.org/licenses/>.
 */

#include <pch.h>
#include <OsdTelemetryText.h>
#include <DisplayMonitorInventory.h>
#include <PresentationRates.h>
#include <DisplayWindowGeometry.h>
#include "BackendInputConfig.h"
#include <ApplicationShutdownPolicy.h>
#include <AnalysisDiagnosticTrace.h>
#include <BuildIdentityPolicy.h>
#include <UpdateLauncher.h>
static UINT vpUpdateExitMessage = RegisterWindowMessageW(L"VideoProcessor.UpdateExit.v1");
#include <ModernOperatorLayout.h>
#include <WindowResizeLayout.h>
#include <ModernOperatorStatusPolicy.h>
#include <HdrOsdFormatting.h>

#include <atlstr.h>
#include <algorithm>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <WindowsDisplayDiagnostics.h>
#include <psapi.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cwctype>
#include <fstream>
#include <iomanip>
#include <limits>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>
#include <regex>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "psapi.lib")

#include <version.h>
#include <cie.h>
#include <resource.h>
#include <StringUtils.h>
#include <VideoProcessorApp.h>
#include <microsoft_directshow/video_renderers/DirectShowVideoRenderers.h>
#include <microsoft_directshow/video_renderers/DirectShowMPCVideoRenderer.h>
#include <microsoft_directshow/video_renderers/DirectShowEnhancedVideoRenderer.h>
#include <microsoft_directshow/video_renderers/DirectShowGenericVideoRenderer.h>
#include <microsoft_directshow/video_renderers/DirectShowGenericHDRVideoRenderer.h>
#if defined(_WIN64)
#include <vprenderer/LibplaceboPluginVideoRenderer.h>
#endif
#include <guid.h>
#include <ConfigFile.h>
#include <ConfigurationDiscovery.h>
#include <ConfigurationLiveApply.h>
#include <ConfigurationRpcProtocol.h>
#include <CaptureVideoStatePolicy.h>
#include <DolbyVisionTunnelInput.h>
#include <DeckLinkShortcutSelection.h>
#include <ActiveProfileStatus.h>
#include <ActiveOutputSweepPolicy.h>
#include <EventActionLauncher.h>
#include <DisplayRefreshRateEstimator.h>
#include <DisplayRefreshRatePolicy.h>
#include <RendererGenerationGate.h>
#include <RendererQueueLaunchAudit.h>
#include <RendererProfileConfig.h>
#include <MainConfigSchema.h>
#include <UnifiedProfileRuntime.h>


#include "VideoProcessorDlg.h"

#pragma comment(lib, "Ws2_32.lib")

namespace
{
using Microsoft::WRL::ComPtr;

constexpr UINT CaptureAnalysisDiagnosticsMenuCommand = 0x1ef0;
constexpr UINT CaptureAnalysisDiagnosticsWithFramesMenuCommand = 0x1f00;

constexpr wchar_t ConfigurationEditorRelativePath[] =
	L"config\\VideoProcessorConfig.exe";

CString FormatHdrLuminance(double value)
{
	// Keep the customary one decimal place, but retain meaningful precision
	// for metadata such as a 0.001-nit mastering minimum.
	CString text;
	text.Format(_T("%.05f"), value);
	text.TrimRight(_T('0'));
	if (text[text.GetLength() - 1] == _T('.'))
		text += _T('0');
	return text;
}

CString FormatOsdHdr10(double maxCll, double maxFall,
    double masteringMin, double masteringMax)
{
    return HdrOsdFormatting::Hdr10(maxCll, maxFall, masteringMin, masteringMax);
}

void LogRendererResourceCensus(uint32_t generation, const CString& renderer,
	uint64_t token)
{
	const HANDLE process = GetCurrentProcess();
	PROCESS_MEMORY_COUNTERS_EX memory = {};
	memory.cb = sizeof(memory);
	const BOOL memoryAvailable = GetProcessMemoryInfo(process,
		reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
	DWORD handleCount = 0;
	const BOOL handlesAvailable = GetProcessHandleCount(process, &handleCount);
	DebugLog::Log(
		"Renderer resource census: phase=old-surface-retired generation=%u "
		"renderer=%S token=%llu private_kib=%llu working_set_kib=%llu "
		"peak_working_set_kib=%llu handles=%lu gdi=%lu user=%lu "
		"memory_ok=%d handles_ok=%d",
		generation, static_cast<LPCTSTR>(renderer),
		static_cast<unsigned long long>(token),
		static_cast<unsigned long long>(memory.PrivateUsage / 1024),
		static_cast<unsigned long long>(memory.WorkingSetSize / 1024),
		static_cast<unsigned long long>(memory.PeakWorkingSetSize / 1024),
		handleCount, GetGuiResources(process, GR_GDIOBJECTS),
		GetGuiResources(process, GR_USEROBJECTS),
		memoryAvailable ? 1 : 0, handlesAvailable ? 1 : 0);
}

bool GetApplicationDirectory(std::wstring& directory)
{
	wchar_t modulePath[32768] = {};
	const DWORD length = ::GetModuleFileNameW(nullptr, modulePath,
		ARRAYSIZE(modulePath));
	if (!length || length >= ARRAYSIZE(modulePath))
		return false;
	directory.assign(modulePath, length);
	const size_t separator = directory.find_last_of(L"\\/");
	if (separator == std::wstring::npos)
		return false;
	directory.resize(separator + 1);
	return true;
}

std::wstring ConfigurationEditorPath(const std::wstring& applicationDirectory)
{
	return applicationDirectory + ConfigurationEditorRelativePath;
}

CString AnalysisDiagnosticPathToCString(const char* utf8Path)
{
	if (!utf8Path || !utf8Path[0])
		return CString();

	const int required = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		utf8Path, -1, nullptr, 0);
	if (required <= 0)
		return CString(TEXT("(output folder path unavailable)"));

	std::vector<wchar_t> widePath(static_cast<size_t>(required));
	if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8Path, -1,
		widePath.data(), required) != required)
		return CString(TEXT("(output folder path unavailable)"));
	return CString(widePath.data());
}

bool IsProfileTransitionEvent(const std::string& event)
{
	return event.rfind("profile.", 0) == 0 &&
		event.size() > strlen("profile..changed") &&
		event.compare(event.size() - 8, 8, ".changed") == 0;
}

bool ReadShortcutsForegroundOnly(const ConfigFile& config, bool& enabled,
	std::string& error)
{
	enabled = false;
	std::string raw;
	if (!config.TryGetString("shortcuts", "foreground_only", raw))
		return true;
	if (config.TryGetBool("shortcuts", "foreground_only", enabled))
		return true;
	error = "unsupported value for shortcuts.foreground_only: " + raw;
	return false;
}

bool ReadProfileChangeDisplaySeconds(const ConfigFile& config,
	unsigned int& seconds, std::string& error)
{
	seconds = ProfileChangeOverlay::DefaultDisplaySeconds;
	std::string raw;
	if (!config.TryGetString("general", "profile_change_display_seconds", raw) &&
		!config.TryGetString("command_line", "profile_change_display_seconds", raw))
		return true;
	raw = ConfigFile::Trim(raw);
	try
	{
		size_t consumed = 0;
		const unsigned long parsed = std::stoul(raw, &consumed);
		if (consumed != raw.size() ||
			parsed > ProfileChangeOverlay::MaximumDisplaySeconds)
			throw std::out_of_range("profile change display seconds");
		seconds = static_cast<unsigned int>(parsed);
		return true;
	}
	catch (const std::exception&)
	{
		error = "profile_change_display_seconds must be a whole number from 0 through 60";
		return false;
	}
}

std::wstring ConfigurationEditorDirectory(
	const std::wstring& applicationDirectory)
{
	return applicationDirectory + L"config\\";
}

struct CaptureVideoStateNotification
{
	ACaptureDeviceComPtr source;
	VideoStateComPtr state;
	uint64_t captureEpoch = 0;
	uint64_t sequence = 0;
	uint64_t ingressPublicationUs = 0;
	bool retainedRendererIngress = false;
	CaptureVideoStateChangeClass changeClass =
		CaptureVideoStateChangeClass::Initial;
	uint64_t captureFrameCounter = 0;
	std::chrono::steady_clock::time_point publicationTime;
};

using ConfigurationSnapshot =
	std::map<std::string, std::map<std::string, std::string>>;

constexpr const char* kSnapshotSectionOrderKey = "\x1eprofile_section_order";

ConfigurationSnapshot CaptureConfigurationSnapshot(const ConfigFile& config)
{
	ConfigurationSnapshot snapshot;
	std::map<std::string, size_t> profileOrder;
	for (const std::string& section : config.GetSectionNames())
		if (const auto* values = config.GetSectionValues(section))
		{
			snapshot[section] = *values;
			const std::string profileGroup =
				ConfigurationApplyPolicy::OrderedProfileGroup(section);
			if (!profileGroup.empty())
			{
				// Preserve executable profile precedence for live-apply comparison.
				snapshot[section][kSnapshotSectionOrderKey] =
					std::to_string(profileOrder[profileGroup]++);
			}
		}
	return snapshot;
}

std::vector<std::string> ChangedConfigurationSections(
	const ConfigurationSnapshot& previous,
	const ConfigurationSnapshot& current)
{
	std::set<std::string> names;
	for (const auto& section : previous) names.insert(section.first);
	for (const auto& section : current) names.insert(section.first);
	std::vector<std::string> changed;
	for (const std::string& name : names)
	{
		const auto before = previous.find(name);
		const auto after = current.find(name);
		if (before == previous.end() || after == current.end() ||
			before->second != after->second)
			changed.push_back(name);
	}
	return changed;
}

std::vector<ConfigurationApplyPolicy::Change> ChangedConfigurationValues(
	const ConfigurationSnapshot& previous,
	const ConfigurationSnapshot& current)
{
	std::set<std::string> sections;
	for (const auto& section : previous) sections.insert(section.first);
	for (const auto& section : current) sections.insert(section.first);
	std::vector<ConfigurationApplyPolicy::Change> changed;
	for (const std::string& section : sections)
	{
		std::set<std::string> keys;
		const auto beforeSection = previous.find(section);
		const auto afterSection = current.find(section);
		if (beforeSection != previous.end())
			for (const auto& value : beforeSection->second) keys.insert(value.first);
		if (afterSection != current.end())
			for (const auto& value : afterSection->second) keys.insert(value.first);
		for (const std::string& key : keys)
		{
			const auto before = beforeSection == previous.end() ?
				std::map<std::string, std::string>::const_iterator() :
				beforeSection->second.find(key);
			const auto after = afterSection == current.end() ?
				std::map<std::string, std::string>::const_iterator() :
				afterSection->second.find(key);
			const bool beforePresent = beforeSection != previous.end() &&
				before != beforeSection->second.end();
			const bool afterPresent = afterSection != current.end() &&
				after != afterSection->second.end();
			if (beforePresent != afterPresent ||
				(beforePresent && before->second != after->second))
				changed.push_back({ section, key });
		}
	}
	return changed;
}

bool IsStartupOnlyConfigurationSection(const std::string& section)
{
	return section == "command_line" || section == "general" ||
		section == "renderer_alias" || section == "directshow" ||
		section == "directshow.conversion" ||
		section == "directshow.ppm" || section == "decklink" ||
		section == "logging" || section == "p010_conversion" ||
		section == "ppm_correction";
}

std::string JoinConfigurationSections(const std::vector<std::string>& sections)
{
	std::ostringstream text;
	for (size_t index = 0; index < sections.size(); ++index)
	{
		if (index) text << ", ";
		text << sections[index];
	}
	return text.str();
}

struct ConfigurationEditorSearch
{
	std::wstring expectedPath;
	HWND window = nullptr;
	bool exactInstallationMatch = false;
	int score = -1;
};

bool IsConfigurationEditorTopLevel(HWND window, DWORD expectedProcessId,
	bool requireVisible)
{
	if (!window || !::IsWindow(window) ||
		::GetAncestor(window, GA_ROOT) != window ||
		(requireVisible && !::IsWindowVisible(window)))
		return false;
	DWORD processId = 0;
	::GetWindowThreadProcessId(window, &processId);
	if (!processId || (expectedProcessId && processId != expectedProcessId))
		return false;
	wchar_t className[128] = {};
	wchar_t title[128] = {};
	if (::GetClassNameW(window, className, ARRAYSIZE(className)) <= 0 ||
		_wcsnicmp(className, L"Qt", 2) != 0 ||
		::GetWindowTextW(window, title, ARRAYSIZE(title)) <= 0 ||
		wcscmp(title, L"VideoProcessor Configuration") != 0)
		return false;
	return true;
}

BOOL CALLBACK FindConfigurationEditor(HWND window, LPARAM parameter)
{
	auto* search = reinterpret_cast<ConfigurationEditorSearch*>(parameter);
	if (!IsConfigurationEditorTopLevel(window, 0, false))
		return TRUE;
	DWORD processId = 0;
	GetWindowThreadProcessId(window, &processId);
	HANDLE process = processId ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,
		FALSE, processId) : nullptr;
	if (!process)
		return TRUE;
	wchar_t processPath[32768] = {};
	DWORD processPathLength = ARRAYSIZE(processPath);
	const bool matches = QueryFullProcessImageNameW(process, 0, processPath,
		&processPathLength) &&
		_wcsicmp(processPath, search->expectedPath.c_str()) == 0;
	CloseHandle(process);
	// A running Config from another checkout or deployment must never become
	// this VP instance's editor.  Cross-installation fallback leaves the
	// shortcut talking to stale Qt HWNDs, which is why the first press can be
	// consumed by rediscovery and only the next one reveals the right editor.
	if (!matches)
		return TRUE;
	const int score = (matches ? 1000 : 0) +
		(::IsWindowVisible(window) ? 100 : 0) +
		(!::IsIconic(window) ? 10 : 0);
	if (score > search->score)
	{
		search->window = window;
		search->exactInstallationMatch = matches;
		search->score = score;
	}
	return FALSE;
}

struct ConfigurationEditorProcessSearch
{
	DWORD processId = 0;
	HWND excluded = nullptr;
	HWND window = nullptr;
	int score = -1;
};

BOOL CALLBACK FindConfigurationEditorForProcessCallback(HWND window,
	LPARAM parameter)
{
	auto* search = reinterpret_cast<ConfigurationEditorProcessSearch*>(parameter);
	if (window == search->excluded ||
		!IsConfigurationEditorTopLevel(window, search->processId, false))
		return TRUE;
	const int score = (::IsWindowVisible(window) ? 100 : 0) +
		(!::IsIconic(window) ? 10 : 0);
	if (score > search->score)
	{
		search->window = window;
		search->score = score;
	}
	return TRUE;
}

HWND FindConfigurationEditorForProcess(DWORD processId, HWND excluded)
{
	ConfigurationEditorProcessSearch search{ processId, excluded };
	::EnumWindows(FindConfigurationEditorForProcessCallback,
		reinterpret_cast<LPARAM>(&search));
	return search.window;
}

HWND FindConfigurationEditorForCurrentInstallation()
{
	std::wstring applicationDirectory;
	if (!GetApplicationDirectory(applicationDirectory))
		return nullptr;
	const std::wstring expectedPath =
		ConfigurationEditorPath(applicationDirectory);
	ConfigurationEditorSearch search{ expectedPath };
	EnumWindows(FindConfigurationEditor,
		reinterpret_cast<LPARAM>(&search));
	return search.window;
}

bool SignalConfigurationEditorReveal(DWORD processId)
{
	if (!processId)
		return false;
	// The warm Config process is separate from the foreground VP process.
	// Grant it the one-shot foreground right before signaling reveal; otherwise
	// Windows may show its topmost window without activating it and consume the
	// operator's first selector click merely to activate the editor.
	::AllowSetForegroundWindow(processId);
	const std::wstring eventName =
		ConfigurationLiveApply::ConfigurationEditorRevealEventName(processId);
	HANDLE eventHandle = ::OpenEventW(EVENT_MODIFY_STATE, FALSE,
		eventName.c_str());
	if (!eventHandle)
		return false;
	const bool signaled = ::SetEvent(eventHandle) != FALSE;
	::CloseHandle(eventHandle);
	return signaled;
}

bool SendConfigurationEditorRevealOnce(HWND editor, HWND owner,
	DWORD ownerProcessId, bool& messageDelivered,
	DWORD_PTR& acknowledgement)
{
	messageDelivered = false;
	if (!editor || !::IsWindow(editor))
		return false;
	DWORD editorProcessId = 0;
	::GetWindowThreadProcessId(editor, &editorProcessId);
	if (editorProcessId)
		::AllowSetForegroundWindow(editorProcessId);
	static const UINT activateMessage = ::RegisterWindowMessageW(
		L"VideoProcessor.ConfigEditor.Activate.v1");
	if (!activateMessage)
		return false;
	acknowledgement = 0;
	const LRESULT delivered = ::SendMessageTimeoutW(editor, activateMessage,
		static_cast<WPARAM>(ownerProcessId),
		reinterpret_cast<LPARAM>(owner),
		SMTO_ABORTIFHUNG | SMTO_BLOCK, 400, &acknowledgement);
	DebugLog::Log(
		"Configuration editor reveal attempt: editor=%p pid=%lu owner=%p owner_pid=%lu delivered=%lld ack=%llu",
		reinterpret_cast<void*>(editor), editorProcessId,
		reinterpret_cast<void*>(owner), ownerProcessId,
		static_cast<long long>(delivered),
		static_cast<unsigned long long>(acknowledgement));
	messageDelivered = delivered != 0;
	return ConfigurationLiveApply::ConfigurationEditorRevealAcknowledged(
		messageDelivered, acknowledgement);
}

bool LaunchConfigurationEditorActivationFallback(HWND owner,
	DWORD ownerProcessId)
{
	std::wstring applicationDirectory;
	if (!GetApplicationDirectory(applicationDirectory))
		return false;
	const std::wstring editorPath =
		ConfigurationEditorPath(applicationDirectory);
	const std::wstring workingDirectory =
		ConfigurationEditorDirectory(applicationDirectory);
	if (::GetFileAttributesW(editorPath.c_str()) == INVALID_FILE_ATTRIBUTES)
		return false;
	wchar_t arguments[160] = {};
	swprintf_s(arguments, L"--owner %llu --owner-process %lu",
		static_cast<unsigned long long>(
			reinterpret_cast<UINT_PTR>(owner)), ownerProcessId);
	const HINSTANCE result = ::ShellExecuteW(owner, L"open",
		editorPath.c_str(), arguments, workingDirectory.c_str(), SW_SHOWNORMAL);
	return reinterpret_cast<INT_PTR>(result) > 32;
}

const TCHAR* ToString(RendererResetReason reason)
{
	switch (reason)
	{
	case RendererResetReason::Manual: return TEXT("manual");
	case RendererResetReason::PostRendererStart:
		return TEXT("post-renderer-start");
	case RendererResetReason::RendererSwitch:
		return TEXT("renderer-switch");
	case RendererResetReason::RefreshTransition:
		return TEXT("refresh-transition");
	case RendererResetReason::HostTransition:
		return TEXT("host-transition");
	case RendererResetReason::OutputReadiness:
		return TEXT("output-readiness");
	case RendererResetReason::DisplayTransition: return TEXT("display-transition");
	case RendererResetReason::Resize: return TEXT("resize");
	case RendererResetReason::QueueSizeChange: return TEXT("queue-size-change");
	case RendererResetReason::ProfileChange: return TEXT("profile-change");
	case RendererResetReason::TimingOffsetChange: return TEXT("timing-offset-change");
	case RendererResetReason::QueuePressure: return TEXT("queue-pressure");
	case RendererResetReason::QueueCapacity: return TEXT("queue-capacity");
	case RendererResetReason::SourceGapRecovery: return TEXT("source-gap-recovery");
	case RendererResetReason::LivenessRecovery: return TEXT("liveness-recovery");
	default: return TEXT("none");
	}
}

const char* ResetScopeName(RendererResetScope scope)
{
	switch (scope)
	{
	case RendererResetScope::GraphRetarget: return "graph-retarget";
	case RendererResetScope::Graph: return "graph";
	default: return "live-queue";
	}
}

struct ShortcutDefinition
{
	const char* configKey;
	WORD command;
	WORD defaultKey;
	BYTE defaultModifiers;
	bool rendererSpecific = false;
};

const ShortcutDefinition SHORTCUT_DEFINITIONS[] =
{

	{ "auto_set",              ID_COMMAND_AUTO_SET,               'A',       FCONTROL | FSHIFT },
	{ "fullscreen_exit",       ID_COMMAND_FULLSCREEN_EXIT,        VK_ESCAPE, 0 },
	{ "fullscreen_toggle",     ID_COMMAND_FULLSCREEN_TOGGLE,
		ConfigurationLiveApply::ViewToggleDefaultKey,
		ConfigurationLiveApply::ViewToggleDefaultModifiers },
	{ "reset_stats",           ID_COMMAND_RESET_STATS,            VK_F12,    0 },
	{ "toggle_stats_overlay",  ID_COMMAND_TOGGLE_STATS_OVERLAY,   'I',       FCONTROL },
	{ "capture_rendered_output", ID_COMMAND_CAPTURE_RENDERED_OUTPUT, 'S',     FCONTROL | FALT },
	{ "reapply_rules",         ID_COMMAND_REAPPLY_RULES,            0,         0 },
	{ "show_profiles",         ID_COMMAND_SHOW_PROFILES,           'I',       FCONTROL | FALT },
	{ "pq_set",                ID_COMMAND_PQ_SET,                 'P',       FCONTROL | FSHIFT },
	{ "renderer_restart",      ID_COMMAND_RENDERER_RESTART,       'R',       FSHIFT },
	{ "renderer_reset",        ID_COMMAND_RENDERER_RESET,         'R',       0 },
	{ "capture_1",             ID_COMMAND_CAPTURE_1,              '1',       FCONTROL },
	{ "capture_2",             ID_COMMAND_CAPTURE_2,              '2',       FCONTROL },
	{ "capture_3",             ID_COMMAND_CAPTURE_3,              '3',       FCONTROL },
	{ "capture_4",             ID_COMMAND_CAPTURE_4,              '4',       FCONTROL },
	{ "video_conversion_off",  ID_COMMAND_VC_NONE,                'V',       0 },
	{ "video_conversion_p010", ID_COMMAND_VC_P010,                'V',       FSHIFT },
	{ "config_editor",         ID_COMMAND_CONFIG_EDITOR,          'S',       FCONTROL | FSHIFT },
	{ "toggle_noui",           ID_COMMAND_TOGGLE_NO_UI,
		ConfigurationLiveApply::VideoOnlyToggleDefaultKey,
		ConfigurationLiveApply::VideoOnlyToggleDefaultModifiers },
	{ "display_rules_auto",    ID_COMMAND_DISPLAY_RULE_AUTO,      VK_F4,     0, true },
};

bool TryParseShortcut(const std::string& value, ACCEL& accelerator)
{
	BYTE modifiers = FVIRTKEY;
	std::string keyToken;
	size_t start = 0;
	while (start <= value.size())
	{
		const size_t end = value.find('+', start);
		const std::string token = ConfigFile::Trim(value.substr(start, end - start));
		if (token.empty())
			return false;

		const std::string normalizedToken = ConfigFile::NormalizeName(token);
		if (normalizedToken == "ctrl" || normalizedToken == "control")
			modifiers |= FCONTROL;
		else if (normalizedToken == "alt")
			modifiers |= FALT;
		else if (normalizedToken == "shift")
			modifiers |= FSHIFT;
		else if (keyToken.empty())
			keyToken = token;
		else
			return false;

		if (end == std::string::npos)
			break;
		start = end + 1;
	}

	if (keyToken.empty())
		return false;

	const std::string normalizedKey = ConfigFile::NormalizeName(keyToken);
	WORD key = 0;
	if (normalizedKey == "escape" || normalizedKey == "esc")
		key = VK_ESCAPE;
	else if (normalizedKey == "enter" || normalizedKey == "return")
		key = VK_RETURN;
	else if (normalizedKey.size() >= 2 && normalizedKey[0] == 'f')
	{
		const std::string numberToken = normalizedKey.substr(1);
		if (numberToken.empty() || numberToken.size() > 2 ||
			!std::all_of(numberToken.begin(), numberToken.end(),
				[](unsigned char character) { return std::isdigit(character) != 0; }))
			return false;

		const int functionNumber = std::stoi(numberToken);
		if (functionNumber < 1 || functionNumber > 24)
			return false;
		key = static_cast<WORD>(VK_F1 + functionNumber - 1);
	}
	else if (keyToken.size() == 1 && std::isalnum(static_cast<unsigned char>(keyToken[0])))
	{
		key = static_cast<WORD>(std::toupper(static_cast<unsigned char>(keyToken[0])));
	}
	else
		return false;

	accelerator = { modifiers, key, 0 };
	return true;
}

std::vector<std::string> SplitConfiguredList(const std::string& value)
{
	std::vector<std::string> items;
	std::istringstream stream(value);
	std::string item;
	while (std::getline(stream, item, ','))
	{
		item = ConfigFile::Trim(item);
		if (!item.empty())
			items.push_back(item);
	}
	return items;
}

HACCEL CreateConfiguredAccelerators(
	std::map<WORD, CString>& shaderShortcutRules,
	std::set<WORD>& shaderShortcutKeys,
	std::map<WORD, CString>& displayRuleShortcutRules,
	std::map<WORD, unsigned int>& rendererShortcutIndices,
	std::map<WORD, CString>& unifiedProfileShortcutKeys,
	std::vector<ACCEL>& configuredAccelerators,
	const ConfigFile* stagedMainConfig = nullptr,
	const ConfigFile* stagedRendererConfig = nullptr,
	bool rejectInvalidBindings = false,
	std::string* bindingError = nullptr)
{
	shaderShortcutRules.clear();
	shaderShortcutKeys.clear();
	displayRuleShortcutRules.clear();
	rendererShortcutIndices.clear();
	unifiedProfileShortcutKeys.clear();
	ConfigFile loadedMainConfig;
	const bool hasMainConfig = stagedMainConfig != nullptr ||
		loadedMainConfig.Load();
	const ConfigFile& mainConfig = stagedMainConfig ?
		*stagedMainConfig : loadedMainConfig;
	ConfigFile loadedRendererConfig;
	const bool hasRendererConfig = stagedRendererConfig != nullptr ||
		loadedRendererConfig.Load(ConfigFile::RENDERER_FILENAME);
	const ConfigFile& rendererConfig = stagedRendererConfig ?
		*stagedRendererConfig : loadedRendererConfig;
	RendererProfileConfig::Model unifiedProfileModel;
	std::string unifiedProfileError;
	bool hasNamedLldvProfile = false;
	if (hasMainConfig)
		for (const std::string& section : mainConfig.GetSectionNames())
			if (section.rfind("lldv.", 0) == 0)
			{
				hasNamedLldvProfile = true;
				break;
			}
	const bool hasUnifiedRendererConfig = hasMainConfig &&
		(RendererProfileConfig::IsUnified(mainConfig) ||
		 mainConfig.HasSection("lldv") ||
		 hasNamedLldvProfile) &&
		RendererProfileConfig::Read(mainConfig, unifiedProfileModel, unifiedProfileError);
	std::vector<ACCEL> accelerators;
	std::set<unsigned int> bindings;
	auto failBinding = [bindingError](const std::string& error)
	{
		if (bindingError)
			*bindingError = error;
	};

	for (const auto& definition : SHORTCUT_DEFINITIONS)
	{
		if (hasUnifiedRendererConfig && definition.rendererSpecific)
			continue;
		ACCEL accelerator = { static_cast<BYTE>(FVIRTKEY | definition.defaultModifiers), definition.defaultKey, definition.command };
		bool hasBinding = definition.defaultKey != 0;
		std::string configuredValue;
		const ConfigFile& config =
			definition.rendererSpecific ? rendererConfig : mainConfig;
		const bool hasConfig =
			definition.rendererSpecific ? hasRendererConfig : hasMainConfig;
		if (hasConfig &&
			config.TryGetString("shortcuts", definition.configKey, configuredValue))
		{
			// A present but empty value is an explicit opt-out.  This is
			// intentionally different from an absent key, which keeps the
			// compiled default shortcut.
			if (ConfigFile::Trim(configuredValue).empty())
				continue;

			ACCEL configuredAccelerator = {};
			if (TryParseShortcut(configuredValue, configuredAccelerator))
			{
				configuredAccelerator.cmd = definition.command;
				accelerator = configuredAccelerator;
				hasBinding = true;
			}
			else if (rejectInvalidBindings)
			{
				failBinding(std::string("invalid [shortcuts] ") +
					definition.configKey);
				return nullptr;
			}
		}
		if (!hasBinding)
			continue;

		const unsigned int binding = (static_cast<unsigned int>(accelerator.fVirt) << 16) | accelerator.key;
		if (bindings.insert(binding).second)
		{
			accelerators.push_back(accelerator);
		}
		else
		{
			if (rejectInvalidBindings)
			{
				failBinding(std::string("duplicate [shortcuts] binding for ") +
					definition.configKey);
				return nullptr;
			}
			// A duplicate user binding is ambiguous, so retain the command's
			// compiled default when it is still available.
			if (definition.defaultKey == 0)
				continue;
			accelerator = { static_cast<BYTE>(FVIRTKEY | definition.defaultModifiers), definition.defaultKey, definition.command };
			const unsigned int defaultBinding = (static_cast<unsigned int>(accelerator.fVirt) << 16) | accelerator.key;
			if (bindings.insert(defaultBinding).second)
				accelerators.push_back(accelerator);
		}
	}

	// Renderer shortcuts are indexed by the 1-based, sorted renderer-combo
	// order. This remains unambiguous even when registered renderers have the
	// same friendly name.
	const auto* shortcutValues =
		hasMainConfig ? mainConfig.GetSectionValues("shortcuts") : nullptr;
	if (shortcutValues)
	{
		WORD nextCommand = ID_COMMAND_RENDERER_SELECT_FIRST;
		for (const auto& entry : *shortcutValues)
		{
			unsigned int rendererIndex = 0;
			if (!ConfigFile::TryParseIndexedKey(
				entry.first,
				"render",
				rendererIndex))
				continue;
			// Blank renderer slots are unassigned. Keep their one-based indices,
			// and still reject invalid nonempty bindings during a live apply.
			if (ConfigFile::Trim(entry.second).empty())
				continue;
			if (nextCommand > ID_COMMAND_RENDERER_SELECT_LAST)
			{
				DEBUGLOG("Renderer shortcut '%s' ignored: command capacity exceeded",
					entry.first.c_str());
				break;
			}

			ACCEL accelerator = {};
			if (!TryParseShortcut(entry.second, accelerator))
			{
				if (rejectInvalidBindings)
				{
					failBinding("invalid renderer-selection shortcut " + entry.first);
					return nullptr;
				}
				DEBUGLOG("Invalid shortcut '%s' for renderer index %u",
					entry.second.c_str(),
					rendererIndex);
				continue;
			}
			const unsigned int binding =
				(static_cast<unsigned int>(accelerator.fVirt) << 16) |
				accelerator.key;
			if (!bindings.insert(binding).second)
			{
				if (rejectInvalidBindings)
				{
					failBinding("duplicate renderer-selection shortcut " + entry.first);
					return nullptr;
				}
				DEBUGLOG("Duplicate shortcut '%s' ignored for renderer index %u",
					entry.second.c_str(),
					rendererIndex);
				continue;
			}

			accelerator.cmd = nextCommand;
			accelerators.push_back(accelerator);
			rendererShortcutIndices[nextCommand] = rendererIndex;
			++nextCommand;
		}
	}

	// Shader-rule shortcuts live with their rule rather than in the fixed
	// shortcut table. This permits any external shader chain to be selected at
	// runtime without adding a new command or rebuilding the application.
	// NLS modes are an ordered single-selection group. A cycle binding is
	// represented as one selector carrying the participating sections; the
	// command handler resolves the next section from the current selection.
	if (hasMainConfig && !hasUnifiedRendererConfig)
	{
		std::map<std::string, std::vector<std::string>> nlsCycles;
		for (const std::string& section : mainConfig.GetSectionNames())
		{
			if (section != "shader.nls" && section.rfind("shader.nls.", 0) != 0)
				continue;
			std::string chord;
			if (!mainConfig.TryGetString(section, "cycle_shortcut", chord) ||
				ConfigFile::Trim(chord).empty()) continue;
			std::string canonical;
			if (!RendererProfileConfig::CanonicalizeKeyChord(chord, canonical))
			{
				if (rejectInvalidBindings) { failBinding("invalid NLS cycle shortcut in [" + section + "]"); return nullptr; }
				continue;
			}
			nlsCycles[canonical].push_back(section);
		}
		WORD nextCommand = ID_COMMAND_SHADER_RULE_FIRST;
		for (const auto& cycle : nlsCycles)
		{
			while (shaderShortcutRules.find(nextCommand) != shaderShortcutRules.end()) ++nextCommand;
			if (nextCommand > ID_COMMAND_SHADER_RULE_LAST) break;
			ACCEL accelerator = {};
			if (!TryParseShortcut(cycle.first, accelerator)) continue;
			const unsigned int binding = (static_cast<unsigned int>(accelerator.fVirt) << 16) | accelerator.key;
			if (!bindings.insert(binding).second)
			{
				if (rejectInvalidBindings) { failBinding("duplicate NLS cycle shortcut " + cycle.first); return nullptr; }
				continue;
			}
			accelerator.cmd = nextCommand;
			accelerators.push_back(accelerator);
			CString selector(TEXT("@shader-cycle:"));
			for (size_t i = 0; i < cycle.second.size(); ++i)
			{
				if (i) selector += TEXT("|");
				selector += CString(CStringA(cycle.second[i].c_str()));
			}
			shaderShortcutRules[nextCommand] = selector;
			shaderShortcutKeys.insert(accelerator.key);
			++nextCommand;
		}
	}

	std::string ruleList;
	if (hasMainConfig && !hasUnifiedRendererConfig &&
		mainConfig.TryGetString("shaders", "rules", ruleList))
	{
		std::set<std::string> seenRules;
		std::map<unsigned int, WORD> shaderBindingCommands;
		WORD nextCommand = ID_COMMAND_SHADER_RULE_FIRST;
		for (const std::string& configuredRule : SplitConfiguredList(ruleList))
		{
			while (shaderShortcutRules.find(nextCommand) != shaderShortcutRules.end()) ++nextCommand;
			if (nextCommand > ID_COMMAND_SHADER_RULE_LAST)
				break;
			const std::string rule = ConfigFile::NormalizeName(configuredRule);
			if (!seenRules.insert(rule).second)
				continue;

			const std::string section = "shaders." + rule;
			std::string shortcut;
			if (!mainConfig.TryGetString(section, "shortcut", shortcut))
				continue;

			ACCEL accelerator = {};
			if (!TryParseShortcut(shortcut, accelerator))
			{
				if (rejectInvalidBindings)
				{
					failBinding("invalid shader shortcut in [" + section + "]");
					return nullptr;
				}
				DEBUGLOG("Invalid shortcut '%s' for shader rule '%s'", shortcut.c_str(), rule.c_str());
				continue;
			}

			const unsigned int binding =
				(static_cast<unsigned int>(accelerator.fVirt) << 16) | accelerator.key;
			const auto existingShader =
				shaderBindingCommands.find(binding);
			if (existingShader != shaderBindingCommands.end())
			{
				CString ruleName;
				ruleName.Format(TEXT("%S"), rule.c_str());
				shaderShortcutRules[existingShader->second] += TEXT(",");
				shaderShortcutRules[existingShader->second] += ruleName;
				DEBUGLOG(
					"Shader shortcut '%s' groups effect '%s' with command %u",
					shortcut.c_str(), rule.c_str(),
					existingShader->second);
				continue;
			}
			if (!bindings.insert(binding).second)
			{
				if (rejectInvalidBindings)
				{
					failBinding("shader shortcut conflicts with another command in [" + section + "]");
					return nullptr;
				}
				DEBUGLOG("Shortcut '%s' for shader effect '%s' conflicts with a non-shader command and was ignored", shortcut.c_str(), rule.c_str());
				continue;
			}

			accelerator.cmd = nextCommand;
			accelerators.push_back(accelerator);
			CString ruleName;
			ruleName.Format(TEXT("%S"), rule.c_str());
			shaderShortcutRules[nextCommand] = ruleName;
			shaderShortcutKeys.insert(accelerator.key);
			shaderBindingCommands[binding] = nextCommand;
			++nextCommand;
		}
	}

	// VP-0079 gives shader groups the same expression language as the other
	// selectable configuration. A chord is registered once; the shader resolver
	// applies every group member that chord selects (for example all members of
	// a type=multi cleanup group).
	if (hasMainConfig && !hasUnifiedRendererConfig)
	{
		std::map<unsigned int, WORD> targetShaderBindings;
		WORD nextCommand = ID_COMMAND_SHADER_RULE_FIRST;
		for (const std::string& section : mainConfig.GetSectionNames())
		{
			if (section.rfind("shader.", 0) != 0)
				continue;
			std::string when;
			std::string shortcut;
			mainConfig.TryGetString(section, "when", when);
			mainConfig.TryGetString(section, "shortcut", shortcut);
			std::string mergeError;
			if (!RendererProfileConfig::MergeShortcutIntoWhen(
				shortcut, "[" + section + "]", when, mergeError))
			{
				if (rejectInvalidBindings)
				{
					failBinding("invalid shortcut in [" + section + "]: " +
						mergeError);
					return nullptr;
				}
				DEBUGLOG("Invalid [%S] shortcut ignored for accelerators: %S",
					section.c_str(), mergeError.c_str());
				continue;
			}
			if (when.empty())
				continue;
			DisplayRuleExpression::Expression expression;
			std::string error;
			if (!expression.Compile(when, error, true))
			{
				if (rejectInvalidBindings)
				{
					failBinding("invalid shortcut expression in [" + section +
						"]: " + error);
					return nullptr;
				}
				DEBUGLOG("Invalid [%S] when ignored for accelerators: %S",
					section.c_str(), error.c_str());
				continue;
			}
			for (const std::string& chord : expression.KeyChords())
			{
				while (shaderShortcutRules.find(nextCommand) != shaderShortcutRules.end()) ++nextCommand;
				if (nextCommand > ID_COMMAND_SHADER_RULE_LAST)
					break;
				ACCEL accelerator = {};
				if (!TryParseShortcut(chord, accelerator))
				{
					if (rejectInvalidBindings)
					{
						failBinding("unsupported shortcut " + chord +
							" in [" + section + "]");
						return nullptr;
					}
					DEBUGLOG("Shader key '%S' in [%S] is not a supported accelerator",
						chord.c_str(), section.c_str());
					continue;
				}
				const unsigned int binding =
					(static_cast<unsigned int>(accelerator.fVirt) << 16) |
					accelerator.key;
				if (targetShaderBindings.find(binding) != targetShaderBindings.end())
					continue;
				if (!bindings.insert(binding).second)
				{
					if (rejectInvalidBindings)
					{
						failBinding("shortcut " + chord +
							" conflicts with another command in [" + section + "]");
						return nullptr;
					}
					DEBUGLOG("Shader key '%S' conflicts with an existing command", chord.c_str());
					continue;
				}
				accelerator.cmd = nextCommand;
				accelerators.push_back(accelerator);
				CString selector;
				selector.Format(TEXT("@shader-key:%S"), chord.c_str());
				shaderShortcutRules[nextCommand] = selector;
				shaderShortcutKeys.insert(accelerator.key);
				targetShaderBindings[binding] = nextCommand;
				++nextCommand;
			}
		}
	}

	// Display-rule shortcuts are renderer-specific profiles.  They select a
	// manual override; the renderer returns to automatic selection after a
	// material source transition or when display_rules_auto is pressed.
	std::string displayRuleList;
	if (hasRendererConfig && rendererConfig.TryGetString("display_rules", "rules", displayRuleList))
	{
		std::set<std::string> seenRules;
		WORD nextCommand = ID_COMMAND_DISPLAY_RULE_FIRST;
		for (const std::string& configuredRule : SplitConfiguredList(displayRuleList))
		{
			if (nextCommand > ID_COMMAND_DISPLAY_RULE_LAST)
				break;
			const std::string rule = ConfigFile::NormalizeName(configuredRule);
			if (!seenRules.insert(rule).second)
				continue;

			std::string shortcut;
			if (!rendererConfig.TryGetString("display_rules." + rule, "shortcut", shortcut))
				continue;

			ACCEL accelerator = {};
			if (!TryParseShortcut(shortcut, accelerator))
			{
				if (rejectInvalidBindings)
				{
					failBinding("invalid display-rule shortcut " + rule);
					return nullptr;
				}
				DEBUGLOG("Invalid shortcut '%s' for display rule '%s'", shortcut.c_str(), rule.c_str());
				continue;
			}

			const unsigned int binding =
				(static_cast<unsigned int>(accelerator.fVirt) << 16) | accelerator.key;
			if (!bindings.insert(binding).second)
			{
				if (rejectInvalidBindings)
				{
					failBinding("duplicate display-rule shortcut " + rule);
					return nullptr;
				}
				DEBUGLOG("Duplicate shortcut '%s' ignored for display rule '%s'", shortcut.c_str(), rule.c_str());
				continue;
			}

			accelerator.cmd = nextCommand;
			accelerators.push_back(accelerator);
			CString ruleName;
			ruleName.Format(TEXT("%S"), rule.c_str());
			displayRuleShortcutRules[nextCommand] = ruleName;
			++nextCommand;
		}
	}

	// Register one command per canonical key, not per profile. The renderer then
	// resolves all matching groups from that single physical key event.
	if (hasUnifiedRendererConfig)
	{
		std::vector<std::string> chords;
		if (!RendererProfileConfig::CollectKeyChords(unifiedProfileModel, chords, unifiedProfileError))
		{
			if (rejectInvalidBindings)
			{
				failBinding("unified shortcut discovery failed: " +
					unifiedProfileError);
				return nullptr;
			}
			DEBUGLOG("Unified renderer shortcut discovery failed: %s", unifiedProfileError.c_str());
		}
		else
		{
			WORD nextCommand = ID_COMMAND_UNIFIED_PROFILE_FIRST;
			for (const std::string& chord : chords)
			{
				if (nextCommand > ID_COMMAND_UNIFIED_PROFILE_LAST) break;
				ACCEL accelerator = {};
				if (!TryParseShortcut(chord, accelerator)) { if (rejectInvalidBindings) { failBinding("invalid unified profile shortcut " + chord); return nullptr; } DEBUGLOG("Invalid unified profile shortcut '%s'", chord.c_str()); continue; }
				const unsigned int binding = (static_cast<unsigned int>(accelerator.fVirt) << 16) | accelerator.key;
				const bool isNewBinding = bindings.insert(binding).second;
				if (isNewBinding)
				{
					accelerator.cmd = nextCommand;
					accelerators.push_back(accelerator);
				}
				else
				{
					auto existing = accelerators.end();
					for (auto candidate = accelerators.begin();
						candidate != accelerators.end(); ++candidate)
						if (((static_cast<unsigned int>(candidate->fVirt) << 16) |
							candidate->key) == binding)
						{
							existing = candidate;
							break;
						}
					const auto renderer = existing != accelerators.end() ?
						rendererShortcutIndices.find(existing->cmd) :
						rendererShortcutIndices.end();
					if (renderer == rendererShortcutIndices.end())
					{
						if (rejectInvalidBindings) { failBinding("duplicate unified profile shortcut " + chord); return nullptr; }
						DEBUGLOG("Duplicate unified profile shortcut '%s' ignored", chord.c_str());
						continue;
					}

					// A renderer selection and a unified profile are intentionally
					// composable: one chord selects both. Reuse the physical
					// accelerator and retain the renderer index under the unified
					// command so its handler can dispatch both operations.
					const unsigned int rendererIndex = renderer->second;
					rendererShortcutIndices.erase(renderer);
					existing->cmd = nextCommand;
					rendererShortcutIndices[nextCommand] = rendererIndex;
					DEBUGLOG("Paired shortcut '%s': render.%u plus unified profile",
						chord.c_str(), rendererIndex);
				}
				CString keyName; keyName.Format(TEXT("%S"), chord.c_str());
				unifiedProfileShortcutKeys[nextCommand] = keyName;
				++nextCommand;
			}
		}
	}

	configuredAccelerators = accelerators;
	return CreateAcceleratorTable(accelerators.data(), static_cast<int>(accelerators.size()));
}

// Modern needs to observe VP shortcuts while another application owns focus,
// but keyboard Raw Input registration is process-wide and conflicts with
// in-process renderers such as madVR. Keep the observer on its own message
// thread, post VP commands without consuming the original key, and leave the
// normal MFC/DirectShow message-drain route authoritative while VP owns focus.
class GlobalShortcutObserver
{
public:
	static bool Start(HWND target, const std::vector<ACCEL>& accelerators,
		bool sameProcessOnly = false)
	{
		Stop();
		if (!target || accelerators.empty())
			return false;
		s_target = target;
		s_accelerators = accelerators;
		s_sameProcessOnly = sameProcessOnly;
		s_readyEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
		if (!s_readyEvent)
		{
			ClearState();
			return false;
		}
		s_thread = ::CreateThread(nullptr, 0, ThreadProcedure, nullptr, 0,
			&s_threadId);
		if (!s_thread)
		{
			::CloseHandle(s_readyEvent);
			s_readyEvent = nullptr;
			ClearState();
			return false;
		}
		const DWORD ready = ::WaitForSingleObject(s_readyEvent, 2000);
		::CloseHandle(s_readyEvent);
		s_readyEvent = nullptr;
		if (ready != WAIT_OBJECT_0 || !s_hook)
		{
			Stop();
			return false;
		}
		return true;
	}

	static void Stop()
	{
		if (s_thread)
		{
			if (s_threadId)
				::PostThreadMessageW(s_threadId, WM_QUIT, 0, 0);
			::WaitForSingleObject(s_thread, INFINITE);
			::CloseHandle(s_thread);
		}
		s_thread = nullptr;
		s_threadId = 0;
		s_hook = nullptr;
		ClearState();
	}

	static bool IsRunning() { return s_thread != nullptr && s_hook != nullptr; }

private:
	static void ClearState()
	{
		s_target = nullptr;
		s_accelerators.clear();
		s_pressedKeys.clear();
		s_sameProcessOnly = false;
	}

	static DWORD WINAPI ThreadProcedure(void*)
	{
		MSG message = {};
		::PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
		s_hook = ::SetWindowsHookExW(WH_KEYBOARD_LL, HookProcedure,
			::GetModuleHandleW(nullptr), 0);
		if (s_readyEvent)
			::SetEvent(s_readyEvent);
		if (s_hook)
		{
			while (::GetMessageW(&message, nullptr, 0, 0) > 0)
			{
				::TranslateMessage(&message);
				::DispatchMessageW(&message);
			}
			::UnhookWindowsHookEx(s_hook);
			s_hook = nullptr;
		}
		return 0;
	}

	static LRESULT CALLBACK HookProcedure(int code, WPARAM message,
		LPARAM parameter)
	{
		if (code != HC_ACTION || !s_target)
			return ::CallNextHookEx(s_hook, code, message, parameter);
		const auto* key = reinterpret_cast<const KBDLLHOOKSTRUCT*>(parameter);
		const WORD virtualKey = static_cast<WORD>(key->vkCode);
		const bool keyUp = message == WM_KEYUP || message == WM_SYSKEYUP;
		if (keyUp)
		{
			s_pressedKeys.erase(virtualKey);
			return ::CallNextHookEx(s_hook, code, message, parameter);
		}
		if (message != WM_KEYDOWN && message != WM_SYSKEYDOWN)
			return ::CallNextHookEx(s_hook, code, message, parameter);
		if (!s_pressedKeys.insert(virtualKey).second)
			return ::CallNextHookEx(s_hook, code, message, parameter);

		const HWND foreground = ::GetForegroundWindow();
		DWORD foregroundProcessId = 0;
		if (foreground)
			::GetWindowThreadProcessId(foreground, &foregroundProcessId);
		const HWND configurationEditor =
			FindConfigurationEditorForCurrentInstallation();
		DWORD configurationEditorProcessId = 0;
		if (configurationEditor)
			::GetWindowThreadProcessId(configurationEditor,
				&configurationEditorProcessId);
		const bool configurationModal =
			configurationEditorProcessId != 0 &&
			foregroundProcessId == configurationEditorProcessId;
		// When foreground-only shortcuts are configured, retain only the Config
		// chord here and accept it only while a VP-owned presentation window is
		// foreground. Fullscreen video does not route keyboard input through the
		// main dialog, so without this narrow observer Ctrl+Shift+S is lost.
		const bool mayDispatch = s_sameProcessOnly ?
			!configurationModal && foregroundProcessId == ::GetCurrentProcessId() :
			ConfigurationLiveApply::MayDispatchGlobalShortcut(
				::GetCurrentProcessId(), foregroundProcessId, configurationModal);
		if (!mayDispatch)
		{
			return ::CallNextHookEx(s_hook, code, message, parameter);
		}

		const bool control = (::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
		const bool alt = (::GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
		const bool shift = (::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
		const bool rightAlt = (::GetAsyncKeyState(VK_RMENU) & 0x8000) != 0;
		const ACCEL* matchedAccelerator = nullptr;
		for (const ACCEL& accelerator : s_accelerators)
		{
			if (accelerator.key == virtualKey &&
				ConfigurationLiveApply::ShortcutModifiersMatch(
					(accelerator.fVirt & FCONTROL) != 0,
					(accelerator.fVirt & FALT) != 0,
					(accelerator.fVirt & FSHIFT) != 0,
					control, alt, shift))
			{
				matchedAccelerator = &accelerator;
				break;
			}
		}
		if (!matchedAccelerator && rightAlt)
		{
			for (const ACCEL& accelerator : s_accelerators)
			{
				if (accelerator.cmd == ID_COMMAND_FULLSCREEN_TOGGLE &&
					accelerator.key == virtualKey &&
					ConfigurationLiveApply::FullscreenShortcutModifiersMatch(
						(accelerator.fVirt & FCONTROL) != 0,
						(accelerator.fVirt & FALT) != 0,
						(accelerator.fVirt & FSHIFT) != 0,
						control, alt, shift, rightAlt))
				{
					matchedAccelerator = &accelerator;
					break;
				}
			}
		}
		if (matchedAccelerator)
		{
			const ACCEL& accelerator = *matchedAccelerator;
			if (!ConfigurationLiveApply::MayDispatchBackgroundAccelerator(
				(accelerator.fVirt & FCONTROL) != 0,
				(accelerator.fVirt & FALT) != 0,
				(accelerator.fVirt & FSHIFT) != 0))
			{
				return ::CallNextHookEx(s_hook, code, message, parameter);
			}
			if (accelerator.cmd == ID_COMMAND_CONFIG_EDITOR)
			{
				// The configuration editor owns this key while it has focus so
				// its normal close-to-tray behavior handles the hide operation.
				// VP remains responsible for the global reveal when Config is hidden.
				if (foreground == FindConfigurationEditorForCurrentInstallation())
					return ::CallNextHookEx(s_hook, code, message, parameter);
				const BOOL posted = ::PostMessageW(s_target, WM_COMMAND,
					MAKEWPARAM(accelerator.cmd, 0), 0);
				DebugLog::Log(
					"Background shortcut dispatch: command=%u foreground_pid=%lu posted=%d consume=1",
					static_cast<unsigned>(accelerator.cmd), foregroundProcessId,
					posted ? 1 : 0);
				if (posted)
					return 1;
				return ::CallNextHookEx(s_hook, code, message, parameter);
			}
			const bool consumeOriginal =
				accelerator.cmd == ID_COMMAND_TOGGLE_NO_UI;
			const BOOL posted = ::PostMessageW(s_target, WM_COMMAND,
				MAKEWPARAM(accelerator.cmd, 0), 0);
			DebugLog::Log(
				"Background shortcut dispatch: command=%u foreground_pid=%lu posted=%d consume=%d",
				static_cast<unsigned>(accelerator.cmd), foregroundProcessId,
				posted ? 1 : 0, consumeOriginal ? 1 : 0);
			if (consumeOriginal && posted)
				return 1;
		}
		// Except for the VP-owned runtime UI toggle, do not consume the original.
		// madVR/the foreground application receives its normal keyboard event.
		return ::CallNextHookEx(s_hook, code, message, parameter);
	}

	static HANDLE s_thread;
	static DWORD s_threadId;
	static HANDLE s_readyEvent;
	static HHOOK s_hook;
	static HWND s_target;
	static std::vector<ACCEL> s_accelerators;
	static std::set<WORD> s_pressedKeys;
	static bool s_sameProcessOnly;
};

HANDLE GlobalShortcutObserver::s_thread = nullptr;
DWORD GlobalShortcutObserver::s_threadId = 0;
HANDLE GlobalShortcutObserver::s_readyEvent = nullptr;
HHOOK GlobalShortcutObserver::s_hook = nullptr;
HWND GlobalShortcutObserver::s_target = nullptr;
std::vector<ACCEL> GlobalShortcutObserver::s_accelerators;
std::set<WORD> GlobalShortcutObserver::s_pressedKeys;
bool GlobalShortcutObserver::s_sameProcessOnly = false;

struct DisplayTimingSnapshot
{
	// Long weighted estimate used only by phase-sensitive correction.
	double refreshRateHz = 0.0;
	// Current clean-window estimate used by output readiness.
	double readinessRefreshRateHz = 0.0;
	double readinessEvidenceSeconds = 0.0;
	// Earliest independently validated DXGI evidence. It may initiate the
	// reset/prefill transition, but cannot establish long phase confidence.
	double startupRefreshRateHz = 0.0;
	double startupEvidenceSeconds = 0.0;
	double startupRawWaitRateHz = 0.0;
	double advertisedRefreshRateHz = 0.0;
	double rawWaitRateHz = 0.0;
	int64_t lastVBlankQpc = 0;
	int64_t refreshPeriodQpc = 0;
	int64_t qpcFrequency = 0;
	int64_t rateMeasuredQpc = 0;
	int64_t startupRateMeasuredQpc = 0;
	int64_t measurementStartedQpc = 0;
	int64_t minimumWaitIntervalQpc = 0;
	int64_t maximumWaitIntervalQpc = 0;
	int64_t startupMinimumWaitIntervalQpc = 0;
	int64_t startupMaximumWaitIntervalQpc = 0;
	uint64_t intervalsObserved = 0;
	uint64_t rawWaitIntervalsObserved = 0;
	uint64_t startupIntervalsObserved = 0;
	uint64_t startupRawWaitIntervalsObserved = 0;
	uint64_t generation = 0;
	bool rateStable = false;
	bool readinessEvidenceReady = false;
	bool startupEvidenceReady = false;
	bool dwmCompositionEnabled = false;
	HRESULT dwmTimingResult = E_FAIL;
};

std::wstring GetMonitorDeviceName(HWND hwnd)
{
	const HMONITOR monitor = hwnd ?
		MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) : nullptr;
	if (!monitor)
		return std::wstring();

	MONITORINFOEX monitorInfo = {};
	monitorInfo.cbSize = sizeof(monitorInfo);
	return GetMonitorInfo(monitor, &monitorInfo) ?
		std::wstring(monitorInfo.szDevice) : std::wstring();
}

// QueryDisplayConfig exposes the active target path rate as a rational number
// (for example 24000/1001), unlike EnumDisplaySettings' integer-only
// dmDisplayFrequency.  It is a configured display-mode diagnostic, not a
// physical-vblank measurement, but is a useful independent source when DWM
// and DXGI timing disagree.
double GetActiveTargetRefreshRate(HWND hwnd, DISPLAYCONFIG_TARGET_DEVICE_NAME* targetName = nullptr)
{
	const HMONITOR monitor = hwnd ?
		MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) : nullptr;
	if (!monitor)
		return 0.0;

	MONITORINFOEX monitorInfo = {};
	monitorInfo.cbSize = sizeof(monitorInfo);
	if (!GetMonitorInfo(monitor, &monitorInfo))
		return 0.0;

	UINT32 pathCount = 0;
	UINT32 modeCount = 0;
	if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount,
		&modeCount) != ERROR_SUCCESS || pathCount == 0)
		return 0.0;

	std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
	std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
	if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(),
		&modeCount, modes.data(), nullptr) != ERROR_SUCCESS)
	{
		return 0.0;
	}

	for (UINT32 pathIndex = 0; pathIndex < pathCount; ++pathIndex)
	{
		const DISPLAYCONFIG_PATH_INFO& path = paths[pathIndex];
		DISPLAYCONFIG_SOURCE_DEVICE_NAME sourceName = {};
		sourceName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
		sourceName.header.size = sizeof(sourceName);
		sourceName.header.adapterId = path.sourceInfo.adapterId;
		sourceName.header.id = path.sourceInfo.id;
		if (DisplayConfigGetDeviceInfo(&sourceName.header) != ERROR_SUCCESS ||
			wcscmp(sourceName.viewGdiDeviceName, monitorInfo.szDevice) != 0)
		{
			continue;
		}

		// Reuse the timing path for the actual window. Resolve a friendly name
		// once per target, never from the preference or the primary desktop.
		if (targetName)
		{
			const auto& target = path.targetInfo;
			const auto& h = targetName->header;
			if (!h.size || h.id != target.id || h.adapterId.LowPart != target.adapterId.LowPart ||
				h.adapterId.HighPart != target.adapterId.HighPart)
			{
				*targetName = {};
				targetName->header = { DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME,
					sizeof(*targetName), target.adapterId, target.id };
				if (DisplayConfigGetDeviceInfo(&targetName->header) != ERROR_SUCCESS)
					targetName->monitorFriendlyDeviceName[0] = 0;
			}
		}
		const DISPLAYCONFIG_RATIONAL& refreshRate = path.targetInfo.refreshRate;
		if (refreshRate.Numerator > 0 && refreshRate.Denominator > 0)
		{
			return static_cast<double>(refreshRate.Numerator) /
				static_cast<double>(refreshRate.Denominator);
		}
	}

	return 0.0;
}

class DisplayRefreshRateSampler
{
public:
	DisplayRefreshRateSampler()
		: m_thread(&DisplayRefreshRateSampler::Run, this)
	{
	}

	void SetWindow(HWND hwnd)
	{
		const HMONITOR monitor = hwnd ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) : nullptr;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_window == hwnd && m_monitor == monitor)
				return;
			m_window = hwnd;
			m_monitor = monitor;
			m_nominalRateHz = 0.0;
			++m_targetGeneration;
			ClearMeasurementLocked();
		}
		m_wake.notify_one();
	}

	void SetNominalRate(double nominalRateHz)
	{
		const double normalizedRate =
			std::isfinite(nominalRateHz) && nominalRateHz >= 10.0 &&
			nominalRateHz <= 240.0 ? nominalRateHz : 0.0;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (std::fabs(m_nominalRateHz - normalizedRate) < 0.01)
				return;
			m_nominalRateHz = normalizedRate;
			++m_targetGeneration;
			ClearMeasurementLocked();
		}
		m_wake.notify_one();
	}

	void ResetMeasurement()
	{
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			++m_targetGeneration;
			ClearMeasurementLocked();
		}
		m_wake.notify_one();
	}

	void SetPhaseTracking(bool enabled)
	{
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_phaseTracking == enabled)
				return;
			m_phaseTracking = enabled;
		}
		m_wake.notify_one();
	}

	double GetRate() const
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_rate;
	}

	DisplayTimingSnapshot GetTimingSnapshot() const
	{
		DisplayTimingSnapshot result;
		std::lock_guard<std::mutex> lock(m_mutex);
		result.refreshRateHz = m_rate;
		result.readinessRefreshRateHz = m_readinessRate;
		result.readinessEvidenceSeconds = m_readinessEvidenceSeconds;
		result.startupRefreshRateHz = m_startupRate;
		result.startupEvidenceSeconds = m_startupEvidenceSeconds;
		result.startupRawWaitRateHz = m_startupRawWaitRate;
		result.lastVBlankQpc = m_lastVBlankQpc.load(std::memory_order_acquire);
		result.refreshPeriodQpc = m_refreshPeriodQpc.load(std::memory_order_acquire);
		result.qpcFrequency = m_qpcFrequency;
		result.rateMeasuredQpc = m_rateMeasuredQpc;
		result.startupRateMeasuredQpc = m_startupRateMeasuredQpc;
		result.measurementStartedQpc = m_measurementStartedQpc;
		result.intervalsObserved = m_intervalsObserved;
		result.rawWaitRateHz = m_rawWaitRate;
		result.minimumWaitIntervalQpc = m_minimumWaitIntervalQpc;
		result.maximumWaitIntervalQpc = m_maximumWaitIntervalQpc;
		result.rawWaitIntervalsObserved = m_rawWaitIntervalsObserved;
		result.startupMinimumWaitIntervalQpc =
			m_startupMinimumWaitIntervalQpc;
		result.startupMaximumWaitIntervalQpc =
			m_startupMaximumWaitIntervalQpc;
		result.startupIntervalsObserved = m_startupIntervalsObserved;
		result.startupRawWaitIntervalsObserved =
			m_startupRawWaitIntervalsObserved;
		result.generation = m_targetGeneration;
		result.rateStable = m_rateStable;
		result.readinessEvidenceReady = m_readinessEvidenceReady;
		result.startupEvidenceReady = m_startupEvidenceReady;
		return result;
	}

private:
	void ClearMeasurementLocked()
	{
		m_rate = 0.0;
		m_readinessRate = 0.0;
		m_readinessEvidenceSeconds = 0.0;
		m_startupRate = 0.0;
		m_startupEvidenceSeconds = 0.0;
		m_startupRawWaitRate = 0.0;
		m_rateMeasuredQpc = 0;
		m_startupRateMeasuredQpc = 0;
		m_measurementStartedQpc = 0;
		m_intervalsObserved = 0;
		m_rawWaitRate = 0.0;
		m_minimumWaitIntervalQpc = 0;
		m_maximumWaitIntervalQpc = 0;
		m_rawWaitIntervalsObserved = 0;
		m_startupMinimumWaitIntervalQpc = 0;
		m_startupMaximumWaitIntervalQpc = 0;
		m_startupIntervalsObserved = 0;
		m_startupRawWaitIntervalsObserved = 0;
		m_rateStable = false;
		m_readinessEvidenceReady = false;
		m_startupEvidenceReady = false;
		m_lastVBlankQpc.store(0, std::memory_order_release);
		m_refreshPeriodQpc.store(0, std::memory_order_release);
	}

	uint64_t InvalidateMeasurementGeneration(
		uint64_t expectedGeneration, bool& invalidatedCurrentGeneration)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		invalidatedCurrentGeneration = m_targetGeneration == expectedGeneration;
		if (invalidatedCurrentGeneration)
		{
			++m_targetGeneration;
			ClearMeasurementLocked();
		}
		return m_targetGeneration;
	}

	void WaitForGenerationChangeOrTimeout(
		uint64_t generation, std::chrono::milliseconds timeout)
	{
		std::unique_lock<std::mutex> lock(m_mutex);
		m_wake.wait_for(lock, timeout, [this, generation] {
			return m_targetGeneration != generation;
		});
	}

	void InvalidateAndBackoff(uint64_t expectedGeneration)
	{
		bool invalidatedCurrentGeneration = false;
		const uint64_t retryGeneration = InvalidateMeasurementGeneration(
			expectedGeneration, invalidatedCurrentGeneration);
		if (invalidatedCurrentGeneration)
			WaitForGenerationChangeOrTimeout(
				retryGeneration, std::chrono::milliseconds(100));
	}

	static bool FindOutput(HMONITOR monitor, ComPtr<IDXGIOutput>& result)
	{
		ComPtr<IDXGIFactory1> factory;
		if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
			return false;

		for (UINT adapterIndex = 0;; ++adapterIndex)
		{
			ComPtr<IDXGIAdapter1> adapter;
			if (factory->EnumAdapters1(adapterIndex, &adapter) == DXGI_ERROR_NOT_FOUND)
				break;

			for (UINT outputIndex = 0;; ++outputIndex)
			{
				ComPtr<IDXGIOutput> output;
				if (adapter->EnumOutputs(outputIndex, &output) == DXGI_ERROR_NOT_FOUND)
					break;

				DXGI_OUTPUT_DESC desc = {};
				if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor)
				{
					result = output;
					return true;
				}
			}
		}
		return false;
	}

	void Run()
	{
		CoInitializeEx(nullptr, COINIT_MULTITHREADED);

		LARGE_INTEGER frequency = {};
		QueryPerformanceFrequency(&frequency);
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_qpcFrequency = frequency.QuadPart;
		}

		for (;;)
		{
			HMONITOR monitor = nullptr;
			double nominalRateHz = 0.0;
			uint64_t targetGeneration = 0;
			{
				std::unique_lock<std::mutex> lock(m_mutex);
				m_wake.wait(lock, [this] { return m_monitor != nullptr; });
				monitor = m_monitor;
				nominalRateHz = m_nominalRateHz;
				targetGeneration = m_targetGeneration;
			}

			ComPtr<IDXGIOutput> output;
			if (!FindOutput(monitor, output))
			{
				std::unique_lock<std::mutex> lock(m_mutex);
				m_wake.wait_for(lock, std::chrono::seconds(1), [this, targetGeneration] {
					return m_targetGeneration != targetGeneration;
				});
				continue;
			}

			// Estimate the selected output's cadence from successive QPC timestamps
			// taken after WaitForVBlank returns. These are worker wake observations,
			// not exact physical-vblank phase timestamps. The worker can be descheduled
			// across multiple refreshes, so compensate for plausible multi-period gaps.
			// Seed the interval estimate from the selected target's nominal rate; keep
			// DWM timing out of this independent output-wake measurement.
			// The estimator keeps three deliberately distinct evidence products:
			// a post-transition quarantine, a clean current rate for readiness,
			// and a longer recency-weighted rate for phase correction.
			constexpr double kPublishIntervalSeconds = 1.0;
			LARGE_INTEGER first = {};
			LARGE_INTEGER last = {};
			LARGE_INTEGER previous = {};
			long double estimatedRefreshPeriodQpc = 0.0L;
			if (nominalRateHz > 0.0)
			{
				estimatedRefreshPeriodQpc =
					static_cast<long double>(frequency.QuadPart) /
					static_cast<long double>(nominalRateHz);
			}
			DisplayRefreshRateEstimator rateEstimator(frequency.QuadPart);
			int64_t lastPublishedQpc = 0;
			unsigned int samples = 0;
			for (;;)
			{
				if (output->WaitForVBlank() != S_OK)
				{
					InvalidateAndBackoff(targetGeneration);
					break;
				}

				LARGE_INTEGER now = {};
				QueryPerformanceCounter(&now);
				int64_t elapsedSincePreviousQpc = 0;
				if (samples == 0)
				{
					first = now;
					previous = now;
				}
				else
				{
					elapsedSincePreviousQpc = now.QuadPart - previous.QuadPart;
					const long double targetPeriodQpc = nominalRateHz > 0.0 ?
						static_cast<long double>(frequency.QuadPart) / nominalRateHz :
						estimatedRefreshPeriodQpc;
					const long double maximumGapQpc = std::max(
						0.5L * frequency.QuadPart, targetPeriodQpc * 8.0L);
					const int64_t minimumWakeIntervalQpc = std::max<int64_t>(
						1, frequency.QuadPart / 1000);
					if (elapsedSincePreviousQpc <= 0 ||
						elapsedSincePreviousQpc < minimumWakeIntervalQpc ||
						static_cast<long double>(elapsedSincePreviousQpc) > maximumGapQpc)
					{
						InvalidateAndBackoff(targetGeneration);
						break;
					}
					if (estimatedRefreshPeriodQpc <= 0.0L)
						estimatedRefreshPeriodQpc =
							static_cast<long double>(elapsedSincePreviousQpc);

					const uint64_t elapsedIntervals = std::max<uint64_t>(1,
						static_cast<uint64_t>(llround(
							static_cast<long double>(elapsedSincePreviousQpc) /
							estimatedRefreshPeriodQpc)));
					rateEstimator.Observe(now.QuadPart, elapsedSincePreviousQpc,
						elapsedIntervals);

					// A single normal interval refines the period. A compensated
					// multi-interval gap is also useful, but give it less weight so a
					// long scheduler pause cannot move the rate materially.
					const long double observedPeriod =
						static_cast<long double>(elapsedSincePreviousQpc) / elapsedIntervals;
					if (observedPeriod > estimatedRefreshPeriodQpc * 0.5L &&
						observedPeriod < estimatedRefreshPeriodQpc * 1.5L)
					{
						const long double weight = elapsedIntervals == 1 ? 0.10L : 0.02L;
						estimatedRefreshPeriodQpc +=
							(observedPeriod - estimatedRefreshPeriodQpc) * weight;
					}
					previous = now;
				}
				{
					std::lock_guard<std::mutex> lock(m_mutex);
					if (m_targetGeneration != targetGeneration)
						break;
					m_lastVBlankQpc.store(now.QuadPart, std::memory_order_release);
					if (samples == 0)
						m_measurementStartedQpc = first.QuadPart;
				}
				last = now;
				++samples;

				const DisplayRefreshRateEstimatorSnapshot estimate =
					rateEstimator.Snapshot();
				if (estimate.materialRateChangeDetected)
				{
					std::lock_guard<std::mutex> lock(m_mutex);
					if (m_targetGeneration == targetGeneration)
					{
						DebugLog::Log(
							"Display-rate measurement invalidated: fast=%.6f Hz "
							"weighted=%.6f Hz; collecting a new generation",
							estimate.fastRateHz, estimate.phaseRateHz);
						++m_targetGeneration;
						ClearMeasurementLocked();
					}
					break;
				}
				const bool rateHasBeenPublished = lastPublishedQpc != 0;
				const bool publishRate = !rateHasBeenPublished ||
						(last.QuadPart - lastPublishedQpc) >=
							static_cast<int64_t>(kPublishIntervalSeconds * frequency.QuadPart);
				{
					std::lock_guard<std::mutex> lock(m_mutex);
					if (m_targetGeneration == targetGeneration)
					{
						m_intervalsObserved = estimate.recentCompensatedIntervals;
						m_rawWaitIntervalsObserved = estimate.recentRawIntervals;
						m_minimumWaitIntervalQpc =
							estimate.recentMinimumWaitIntervalQpc;
						m_maximumWaitIntervalQpc =
							estimate.recentMaximumWaitIntervalQpc;
						m_startupIntervalsObserved =
							estimate.startupCompensatedIntervals;
						m_startupRawWaitIntervalsObserved =
							estimate.startupRawIntervals;
						m_startupMinimumWaitIntervalQpc =
							estimate.startupMinimumWaitIntervalQpc;
						m_startupMaximumWaitIntervalQpc =
							estimate.startupMaximumWaitIntervalQpc;
					}
				}
				if (publishRate)
				{
					if (estimate.startupRateHz >= 10.0 &&
						estimate.startupRateHz <= 240.0)
					{
						std::lock_guard<std::mutex> lock(m_mutex);
						if (m_targetGeneration == targetGeneration)
						{
							m_startupRate = estimate.startupRateHz;
							m_startupEvidenceSeconds =
								estimate.startupEvidenceSeconds;
							m_startupRawWaitRate =
								estimate.startupRawWaitRateHz;
							m_startupEvidenceReady =
								estimate.startupEvidenceReady;
							m_startupRateMeasuredQpc = last.QuadPart;
						}
					}
					if (estimate.phaseRateHz > 0.0)
					{
						const double rate = estimate.phaseRateHz;
						if (rate >= 20.0 && rate <= 120.0)
						{
							std::lock_guard<std::mutex> lock(m_mutex);
							if (m_targetGeneration == targetGeneration)
							{
								m_rate = rate;
								m_readinessRate = estimate.readinessRateHz;
								m_readinessEvidenceSeconds =
									estimate.evidenceSeconds;
								m_readinessEvidenceReady =
									estimate.readinessEvidenceReady;
								m_rawWaitRate = estimate.recentRawWaitRateHz;
								m_rateMeasuredQpc = last.QuadPart;
								m_rateStable = estimate.phaseEvidenceReady;
								m_refreshPeriodQpc.store(
									static_cast<int64_t>(llround(
										static_cast<double>(frequency.QuadPart) / rate)),
									std::memory_order_release);
							}
						}
					}
					lastPublishedQpc = last.QuadPart;
					// The model separates current readiness and weighted phase evidence;
					// neither can borrow validity from a prior display generation.
				}

				std::lock_guard<std::mutex> lock(m_mutex);
				if (m_targetGeneration != targetGeneration)
					break;
			}
		}
	}

	mutable std::mutex m_mutex;
	std::condition_variable m_wake;
	std::thread m_thread;
	HWND m_window = nullptr;
	HMONITOR m_monitor = nullptr;
	double m_nominalRateHz = 0.0;
	uint64_t m_targetGeneration = 0;
	double m_rate = 0.0;
	double m_readinessRate = 0.0;
	double m_readinessEvidenceSeconds = 0.0;
	double m_startupRate = 0.0;
	double m_startupEvidenceSeconds = 0.0;
	double m_startupRawWaitRate = 0.0;
	double m_rawWaitRate = 0.0;
	int64_t m_rateMeasuredQpc = 0;
	int64_t m_startupRateMeasuredQpc = 0;
	int64_t m_measurementStartedQpc = 0;
	uint64_t m_intervalsObserved = 0;
	uint64_t m_rawWaitIntervalsObserved = 0;
	int64_t m_minimumWaitIntervalQpc = 0;
	int64_t m_maximumWaitIntervalQpc = 0;
	int64_t m_startupMinimumWaitIntervalQpc = 0;
	int64_t m_startupMaximumWaitIntervalQpc = 0;
	bool m_rateStable = false;
	bool m_readinessEvidenceReady = false;
	bool m_startupEvidenceReady = false;
	uint64_t m_startupIntervalsObserved = 0;
	uint64_t m_startupRawWaitIntervalsObserved = 0;
	bool m_phaseTracking = false;
	int64_t m_qpcFrequency = 0;
	std::atomic<int64_t> m_lastVBlankQpc = 0;
	std::atomic<int64_t> m_refreshPeriodQpc = 0;
};

// IDXGIOutput::WaitForVBlank has no cancellation mechanism. Keep this sampler
// alive for the process lifetime so application shutdown can never block while
// joining the worker.
DisplayRefreshRateSampler* g_displayRefreshRateSampler = new DisplayRefreshRateSampler();

// DWM exposes the compositor's measured refresh period in QPC ticks.  This is
// non-blocking and therefore safe to sample from the UI stats timer.
DisplayTimingSnapshot GetDisplayTimingSnapshot(HWND hwnd)
{
	DisplayTimingSnapshot result;
	BOOL compositionEnabled = FALSE;
	result.dwmCompositionEnabled =
		SUCCEEDED(DwmIsCompositionEnabled(&compositionEnabled)) && compositionEnabled;
	DWM_TIMING_INFO timing = {};
	timing.cbSize = sizeof(timing);
	if (!hwnd)
		return result;

	result.dwmTimingResult = DwmGetCompositionTimingInfo(hwnd, &timing);
	if (FAILED(result.dwmTimingResult) || timing.qpcRefreshPeriod == 0)
		return result;

	LARGE_INTEGER qpcFrequency = {};
	if (!QueryPerformanceFrequency(&qpcFrequency) || qpcFrequency.QuadPart <= 0)
		return result;

	const double refreshRate = static_cast<double>(qpcFrequency.QuadPart) /
		static_cast<double>(timing.qpcRefreshPeriod);
	if (refreshRate < 20.0 || refreshRate > 120.0 || timing.qpcVBlank == 0)
		return result;

	result.refreshRateHz = refreshRate;
	if (timing.rateRefresh.uiNumerator > 0 &&
		timing.rateRefresh.uiDenominator > 0)
	{
		result.advertisedRefreshRateHz =
			static_cast<double>(timing.rateRefresh.uiNumerator) /
			static_cast<double>(timing.rateRefresh.uiDenominator);
	}
	result.lastVBlankQpc = timing.qpcVBlank;
	result.refreshPeriodQpc = timing.qpcRefreshPeriod;
	result.qpcFrequency = qpcFrequency.QuadPart;
	return result;
}
}

static UINT WM_CONFIGURATION_EDITOR_ASSOCIATION =
	::RegisterWindowMessageW(L"VideoProcessor.ConfigEditor.Association.v1");
static UINT WM_CONFIGURATION_EDITOR_PRESENTATION_TARGET_ACKNOWLEDGEMENT =
	::RegisterWindowMessageW(
		L"VideoProcessor.ConfigEditor.PresentationTargetAck.v2");

BEGIN_MESSAGE_MAP(CVideoProcessorDlg, CDialog)

	// Pre-baked callbacks
	ON_WM_PAINT()
	ON_WM_SIZE()
	ON_WM_MOVE()
	ON_WM_WINDOWPOSCHANGED()
	ON_WM_QUERYDRAGICON()
	ON_WM_GETMINMAXINFO()
	ON_WM_SETFOCUS()
	ON_WM_CLOSE()
	ON_WM_SYSCOMMAND()
	ON_WM_TIMER()
	ON_WM_DISPLAYCHANGE()

	// UI element messages
	ON_CBN_SELCHANGE(IDC_CAPTURE_DEVICE_COMBO, &CVideoProcessorDlg::OnCaptureDeviceSelected)
	ON_CBN_SELCHANGE(IDC_CAPTURE_INPUT_COMBO, &CVideoProcessorDlg::OnCaptureInputSelected)
	ON_BN_CLICKED(IDC_CAPTURE_RESTART_BUTTON, &CVideoProcessorDlg::OnBnClickedCaptureRestart)
	ON_BN_CLICKED(IDC_TIMING_CLOCK_FRAME_OFFSET_AUTO_CHECK, &CVideoProcessorDlg::OnBnClickedTimingClockFrameOffsetAutoCheck)
	ON_EN_CHANGE(IDC_TIMING_CLOCK_FRAME_OFFSET_EDIT, &CVideoProcessorDlg::OnEnChangeTimingClockFrameOffset)
	ON_CBN_SELCHANGE(IDC_COLORSPACE_CONTAINER_COMBO, &CVideoProcessorDlg::OnColorSpaceContainerSelected)
	ON_CBN_SELCHANGE(IDC_HDR_COLORSPACE_COMBO, &CVideoProcessorDlg::OnHdrColorSpaceSelected)
	ON_CBN_SELCHANGE(IDC_HDR_LUMINANCE_COMBO, &CVideoProcessorDlg::OnHdrLuminanceSelected)
	ON_CBN_SELCHANGE(IDC_RENDERER_COMBO, &CVideoProcessorDlg::OnRendererSelected)
	ON_BN_CLICKED(IDC_RENDERER_RESTART_BUTTON, &CVideoProcessorDlg::OnBnClickedRendererRestart)
	ON_CBN_SELCHANGE(IDC_RENDERER_VIDEO_CONVERSION_COMBO, &CVideoProcessorDlg::OnRendererVideoConversionSelected)
	ON_BN_CLICKED(IDC_RENDERER_VIDEO_FRAME_USE_QUEUE_CHECK, &CVideoProcessorDlg::OnBnClickedRendererVideoFrameUseQueueCheck)
	ON_CBN_SELCHANGE(IDC_RENDERER_SCENE_CORRECTION_MODE_COMBO, &CVideoProcessorDlg::OnRendererSceneCorrectionModeSelected)
	ON_BN_CLICKED(IDC_RENDERER_RESET_BUTTON, &CVideoProcessorDlg::OnBnClickedRendererReset)
	ON_BN_CLICKED(IDC_RENDERER_RESET_AUTO_CHECK, &CVideoProcessorDlg::OnBnClickedRendererResetAutoCheck)
	ON_CBN_SELCHANGE(IDC_RENDERER_DIRECTSHOW_START_STOP_TIME_METHOD_COMBO, &CVideoProcessorDlg::OnRendererDirectShowStartStopTimeMethodSelected)
	ON_CBN_SELCHANGE(IDC_RENDERER_DIRECTSHOW_NOMINAL_RANGE_COMBO, &CVideoProcessorDlg::OnRendererDirectShowNominalRangeSelected)
	ON_CBN_SELCHANGE(IDC_RENDERER_DIRECTSHOW_TRANSFER_FUNCTION_COMBO, &CVideoProcessorDlg::OnRendererDirectShowTransferFunctionSelected)
	ON_CBN_SELCHANGE(IDC_RENDERER_DIRECTSHOW_TRANSFER_MATRIX_COMBO, &CVideoProcessorDlg::OnRendererDirectShowTransferMatrixSelected)
	ON_CBN_SELCHANGE(IDC_RENDERER_DIRECTSHOW_PRIMARIES_COMBO, &CVideoProcessorDlg::OnRendererDirectShowPrimariesSelected)
	ON_BN_CLICKED(IDC_RENDERER_FULL_SCREEN_CHECK, &CVideoProcessorDlg::OnBnClickedRendererFullScreenCheck)
	ON_CBN_SELCHANGE(IDC_FULLSCREENMODE_COMBO, &CVideoProcessorDlg::OnCbnSelchangeFullscreenmodeCombo)


	// Custom messages
	ON_MESSAGE(WM_MESSAGE_CAPTURE_DEVICE_FOUND, &CVideoProcessorDlg::OnMessageCaptureDeviceFound)
	ON_MESSAGE(WM_MESSAGE_CAPTURE_DEVICE_LOST, &CVideoProcessorDlg::OnMessageCaptureDeviceLost)
	ON_MESSAGE(WM_MESSAGE_CAPTURE_DEVICE_STATE_CHANGE, &CVideoProcessorDlg::OnMessageCaptureDeviceStateChange)
	ON_MESSAGE(WM_MESSAGE_CAPTURE_DEVICE_CARD_STATE_CHANGE, &CVideoProcessorDlg::OnMessageCaptureDeviceCardStateChange)
	ON_MESSAGE(WM_MESSAGE_CAPTURE_DEVICE_VIDEO_STATE_CHANGE, &CVideoProcessorDlg::OnMessageCaptureDeviceVideoStateChange)
	ON_MESSAGE(WM_MESSAGE_EVALUATE_RENDERER_START, &CVideoProcessorDlg::OnMessageEvaluateRendererStart)
	ON_MESSAGE(WM_MESSAGE_CAPTURE_DEVICE_ERROR, &CVideoProcessorDlg::OnMessageCaptureDeviceError)
	ON_MESSAGE(WM_MESSAGE_DIRECTSHOW_NOTIFICATION, &CVideoProcessorDlg::OnMessageDirectShowNotification)
	ON_MESSAGE(WM_MESSAGE_DIRECTSHOW_OWNER_COMPLETION, &CVideoProcessorDlg::OnMessageDirectShowOwnerCompletion)
	ON_MESSAGE(WM_MESSAGE_RENDERER_STATE_CHANGE, &CVideoProcessorDlg::OnMessageRendererStateChange)
	ON_MESSAGE(WM_MESSAGE_RENDERER_DETAIL_STRING, &CVideoProcessorDlg::OnMessageRendererDetailString)
	ON_MESSAGE(WM_MESSAGE_EXTERNAL_SHORTCUT, &CVideoProcessorDlg::OnMessageExternalShortcut)
	ON_REGISTERED_MESSAGE(vpUpdateExitMessage, &CVideoProcessorDlg::OnUpdateExit)
	ON_MESSAGE(WM_MESSAGE_FULLSCREEN_HOST_RESIZED, &CVideoProcessorDlg::OnMessageFullscreenHostResized)
	ON_MESSAGE(WM_MESSAGE_RENDERER_LIVE_FRAME, &CVideoProcessorDlg::OnMessageRendererLiveFrame)
	ON_MESSAGE(WM_MESSAGE_RENDERER_RESET_REQUEST, &CVideoProcessorDlg::OnMessageRendererResetRequest)
	ON_MESSAGE(WM_MESSAGE_RENDERER_RETIRED, &CVideoProcessorDlg::OnMessageRendererRetired)
	ON_MESSAGE(WM_MESSAGE_RENDERER_INTENT_READY, &CVideoProcessorDlg::OnMessageRendererIntentReady)
	ON_MESSAGE(WM_MESSAGE_RENDERER_GRAPH_EVENT, &CVideoProcessorDlg::OnMessageRendererGraphEvent)
	ON_MESSAGE(WM_MESSAGE_RENDERER_ACTION_EVENT, &CVideoProcessorDlg::OnMessageRendererActionEvent)
	ON_MESSAGE(WM_MESSAGE_RENDERER_RESTART_REQUIRED, &CVideoProcessorDlg::OnMessageRendererRestartRequired)
	ON_MESSAGE(WM_MESSAGE_RENDERER_QUEUE_CONTRACT_CHANGED, &CVideoProcessorDlg::OnMessageRendererQueueContractChanged)
	ON_MESSAGE(WM_MESSAGE_CONFIGURATION_RPC_REQUEST, &CVideoProcessorDlg::OnConfigurationRpcRequest)
	ON_MESSAGE(WM_MESSAGE_FULLSCREEN_SHELL_REORDER, &CVideoProcessorDlg::OnFullscreenShellReorder)
	ON_MESSAGE(WM_MODERN_OPERATOR_ACTION, &CVideoProcessorDlg::OnMessageModernOperatorAction)

	// Command handlers (from accelerator)
	ON_COMMAND(ID_COMMAND_FULLSCREEN_TOGGLE, &CVideoProcessorDlg::OnCommandFullScreenToggle)
	ON_COMMAND(ID_COMMAND_FULLSCREEN_EXIT, &CVideoProcessorDlg::OnCommandFullScreenExit)
	ON_COMMAND(ID_COMMAND_RENDERER_RESET, &CVideoProcessorDlg::OnCommandRendererReset)
	ON_COMMAND(ID_COMMAND_RENDERER_RESTART, &CVideoProcessorDlg::OnCommandRendererRestart)
	ON_COMMAND(ID_COMMAND_REAPPLY_RULES, &CVideoProcessorDlg::OnCommandReapplyRules)
	ON_COMMAND(ID_COMMAND_SHOW_PROFILES, &CVideoProcessorDlg::OnCommandShowProfiles)

	ON_COMMAND(ID_COMMAND_PQ_SET, &CVideoProcessorDlg::OnCommandPQSet)
	ON_COMMAND(ID_COMMAND_AUTO_SET, &CVideoProcessorDlg::OnCommandAutoSet)

	ON_COMMAND(ID_COMMAND_VC_NONE, &CVideoProcessorDlg::SetVideoConversionOff)
	ON_COMMAND(ID_COMMAND_VC_P010, &CVideoProcessorDlg::SetVideoConversionP010)
	ON_COMMAND(ID_COMMAND_RESET_STATS, &CVideoProcessorDlg::OnCommandResetStats)
	ON_COMMAND(ID_COMMAND_TOGGLE_STATS_OVERLAY, &CVideoProcessorDlg::OnCommandToggleStatsOverlay)
	ON_COMMAND(ID_COMMAND_CAPTURE_RENDERED_OUTPUT, &CVideoProcessorDlg::OnCommandCaptureRenderedOutput)
	ON_COMMAND(ID_COMMAND_DISPLAY_RULE_AUTO, &CVideoProcessorDlg::OnCommandDisplayRuleAuto)
	ON_COMMAND(ID_COMMAND_CONFIG_EDITOR, &CVideoProcessorDlg::OnCommandConfigEditor)
	ON_COMMAND(ID_COMMAND_TOGGLE_NO_UI, &CVideoProcessorDlg::OnCommandToggleNoUi)
	ON_COMMAND(ID_COMMAND_SUBTITLE_TOGGLE, &CVideoProcessorDlg::OnCommandSubtitleToggle)
	ON_MESSAGE(WM_HOTKEY, &CVideoProcessorDlg::OnConfigurationEditorHotkey)
	ON_REGISTERED_MESSAGE(WM_CONFIGURATION_EDITOR_ASSOCIATION,
		&CVideoProcessorDlg::OnConfigurationEditorAssociation)
	ON_REGISTERED_MESSAGE(
		WM_CONFIGURATION_EDITOR_PRESENTATION_TARGET_ACKNOWLEDGEMENT,
		&CVideoProcessorDlg::OnConfigurationEditorPresentationTargetAcknowledgement)
	ON_COMMAND_RANGE(ID_COMMAND_SHADER_RULE_FIRST, ID_COMMAND_SHADER_RULE_LAST, &CVideoProcessorDlg::OnCommandShaderRule)
	ON_COMMAND_RANGE(ID_COMMAND_DISPLAY_RULE_FIRST, ID_COMMAND_DISPLAY_RULE_LAST, &CVideoProcessorDlg::OnCommandDisplayRule)
	ON_COMMAND_RANGE(ID_COMMAND_UNIFIED_PROFILE_FIRST, ID_COMMAND_UNIFIED_PROFILE_LAST, &CVideoProcessorDlg::OnCommandDisplayRule)
	ON_COMMAND_RANGE(ID_COMMAND_RENDERER_SELECT_FIRST, ID_COMMAND_RENDERER_SELECT_LAST, &CVideoProcessorDlg::OnCommandRendererSelect)
	ON_COMMAND_RANGE(ID_COMMAND_CAPTURE_1, ID_COMMAND_CAPTURE_4, &CVideoProcessorDlg::OnSelectCaptureDevice)



END_MESSAGE_MAP()


static const std::vector<std::pair<LPCTSTR, ColorSpace>> COLOLORSPACE_CONTAINER_OPTIONS =
{
	std::make_pair(TEXT("Follow input"),              ColorSpace::UNKNOWN),
	std::make_pair(TEXT("Force BT.2020"),             ColorSpace::BT_2020),
	std::make_pair(TEXT("Force P3-D65 (Display)"),    ColorSpace::P3_D65),
	std::make_pair(TEXT("Force P3-DCI (Theater)"),    ColorSpace::P3_DCI),
	std::make_pair(TEXT("Force P3-D60 (ACES)"),       ColorSpace::P3_D60),
	std::make_pair(TEXT("Force REC.709"),             ColorSpace::REC_709),
	std::make_pair(TEXT("Force REC.601 (NTSC)"),      ColorSpace::REC_601_525),
	std::make_pair(TEXT("Force REC.601 (PAL/SECAM)"), ColorSpace::REC_601_625)
};


static const std::vector<std::pair<LPCTSTR, HdrColorspaceOptions>> HDR_COLORSPACE_OPTIONS =
{
	std::make_pair(TEXT("Follow input"),        HdrColorspaceOptions::HDR_COLORSPACE_FOLLOW_INPUT),
	std::make_pair(TEXT("Follow input (LLDV)"), HdrColorspaceOptions::HDR_COLORSPACE_FOLLOW_INPUT_LLDV),
	std::make_pair(TEXT("Follow container"),    HdrColorspaceOptions::HDR_COLORSPACE_FOLLOW_CONTAINER),
	std::make_pair(TEXT("Force BT.2020"),       HdrColorspaceOptions::HDR_COLORSPACE_BT2020),
	std::make_pair(TEXT("Force P3"),            HdrColorspaceOptions::HDR_COLORSPACE_P3),
	std::make_pair(TEXT("Force REC709"),        HdrColorspaceOptions::HDR_COLORSPACE_REC709)
};


static const std::vector<std::pair<LPCTSTR, HdrLuminanceOptions>> HDR_LUMINANCE_OPTIONS =
{
	std::make_pair(TEXT("Follow input"),        HdrLuminanceOptions::HDR_LUMINANCE_FOLLOW_INPUT),
	std::make_pair(TEXT("Follow input (LLDV)"), HdrLuminanceOptions::HDR_LUMINANCE_FOLLOW_INPUT_LLDV),
	std::make_pair(TEXT("user"),                HdrLuminanceOptions::HDR_LUMINANCE_USER)
};


static const std::vector<DirectShowStartStopTimeMethod> RENDERER_DIRECTSHOW_START_STOP_TIME_OPTIONS =
{
	DirectShowStartStopTimeMethod::DS_SSTM_CLOCK_SMART,
	DirectShowStartStopTimeMethod::DS_SSTM_CLOCK_SMART2,
	// RATIONAL_RATIONAL uses defined rational frame rates instead of hardware timestamps
	DirectShowStartStopTimeMethod::DS_SSTM_RATIONAL_RATIONAL,
	// CLOCK_RATIONAL combines hardware sync with rational duration (new hybrid mode)
	DirectShowStartStopTimeMethod::DS_SSTM_CLOCK_RATIONAL,
	DirectShowStartStopTimeMethod::DS_SSTM_CLOCK_THEO,
	DirectShowStartStopTimeMethod::DS_SSTM_CLOCK_CLOCK,
	DirectShowStartStopTimeMethod::DS_SSTM_THEO_THEO,
	DirectShowStartStopTimeMethod::DS_SSTM_CLOCK_NONE,
	DirectShowStartStopTimeMethod::DS_SSTM_THEO_NONE,
	DirectShowStartStopTimeMethod::DS_SSTM_NONE
};


static const std::vector<std::pair<LPCTSTR, DXVA_NominalRange>> DIRECTSHOW_NOMINAL_RANGE_OPTIONS =
{
	std::make_pair(TEXT("Auto"),             DXVA_NominalRange::DXVA_NominalRange_Unknown),
	std::make_pair(TEXT("Full (0-255)"),     DXVA_NominalRange::DXVA_NominalRange_0_255),
	std::make_pair(TEXT("Limited (16-235)"), DXVA_NominalRange::DXVA_NominalRange_16_235),
	std::make_pair(TEXT("Small (48-208)"),   DXVA_NominalRange::DXVA_NominalRange_48_208)
};


static const std::vector<std::pair<LPCTSTR, DXVA_VideoTransferFunction>> DIRECTSHOW_TRANSFER_FUNCTION_OPTIONS =
{
	std::make_pair(TEXT("Auto"),                      DXVA_VideoTransferFunction::DXVA_VideoTransFunc_Unknown),
	std::make_pair(TEXT("PQ"),                        DIRECTSHOW_VIDEOTRANSFUNC_2084),
	std::make_pair(TEXT("Rec 709 (γ=2.2)"),           DXVA_VideoTransferFunction::DXVA_VideoTransFunc_22_709),
	std::make_pair(TEXT("Bt.2020 constant"),          DIRECTSHOW_VIDEOTRANSFUNC_2020_const),

	std::make_pair(TEXT("True gamma 1.8"),            DXVA_VideoTransferFunction::DXVA_VideoTransFunc_18),
	std::make_pair(TEXT("True gamma 2.0"),            DXVA_VideoTransferFunction::DXVA_VideoTransFunc_20),
	std::make_pair(TEXT("True gamma 2.2"),            DXVA_VideoTransferFunction::DXVA_VideoTransFunc_22),
	std::make_pair(TEXT("True gamma 2.6"),            DIRECTSHOW_VIDEOTRANSFUNC_26),
	std::make_pair(TEXT("True gamma 2.8"),            DXVA_VideoTransferFunction::DXVA_VideoTransFunc_28),

	std::make_pair(TEXT("Linear RGB (γ=1.0)"),        DXVA_VideoTransferFunction::DXVA_VideoTransFunc_10),
	std::make_pair(TEXT("204M (γ=2.2)"),              DXVA_VideoTransferFunction::DXVA_VideoTransFunc_22_240M),
	std::make_pair(TEXT("8-bit gamma 2.2"),           DXVA_VideoTransferFunction::DXVA_VideoTransFunc_22_8bit_sRGB),
	std::make_pair(TEXT("Log 100:1 H.264"),           DIRECTSHOW_VIDEOTRANSFUNC_Log_100),
	std::make_pair(TEXT("Log 316:1 H.264"),           DIRECTSHOW_VIDEOTRANSFUNC_Log_316),
	std::make_pair(TEXT("Rec 709 (γ=2.2) symmetric"), DIRECTSHOW_VIDEOTRANSFUNC_709_sym),
	std::make_pair(TEXT("Bt.2020 non-const"),         DIRECTSHOW_VIDEOTRANSFUNC_2020),
	std::make_pair(TEXT("Hybrid log"),                DIRECTSHOW_VIDEOTRANSFUNC_HLG)
};


static const std::vector<std::pair<LPCTSTR, DXVA_VideoTransferMatrix>> DIRECTSHOW_TRANSFER_MATRIX_OPTIONS =
{
	std::make_pair(TEXT("Auto"),       DXVA_VideoTransferMatrix::DXVA_VideoTransferMatrix_Unknown),
	std::make_pair(TEXT("BT.2020 10"), DIRECTSHOW_VIDEOTRANSFERMATRIX_BT2020_10),
	std::make_pair(TEXT("BT.2020 12"), DIRECTSHOW_VIDEOTRANSFERMATRIX_BT2020_12),
	std::make_pair(TEXT("BT.709"),     DXVA_VideoTransferMatrix::DXVA_VideoTransferMatrix_BT709),
	std::make_pair(TEXT("BT.601"),     DXVA_VideoTransferMatrix::DXVA_VideoTransferMatrix_BT601),
	std::make_pair(TEXT("240M"),       DXVA_VideoTransferMatrix::DXVA_VideoTransferMatrix_SMPTE240M),
	std::make_pair(TEXT("FCC"),        DIRECTSHOW_VIDEOTRANSFERMATRIX_FCC),
	std::make_pair(TEXT("YCgCo"),      DIRECTSHOW_VIDEOTRANSFERMATRIX_YCgCo)
};


static const std::vector<std::pair<LPCTSTR, DXVA_VideoPrimaries>> DIRECTSHOW_PRIMARIES_OPTIONS =
{
	std::make_pair(TEXT("Auto"),         DXVA_VideoPrimaries::DXVA_VideoPrimaries_Unknown),
	std::make_pair(TEXT("BT.2020"),      DIRECTSHOW_VIDEOPRIMARIES_BT2020),
	std::make_pair(TEXT("DCI-P3"),       DIRECTSHOW_VIDEOPRIMARIES_DCI_P3),
	std::make_pair(TEXT("BT.709"),       DXVA_VideoPrimaries::DXVA_VideoPrimaries_BT709),

	std::make_pair(TEXT("NTSC SysM"),    DXVA_VideoPrimaries::DXVA_VideoPrimaries_BT470_2_SysM),
	std::make_pair(TEXT("NTSC SysBG"),   DXVA_VideoPrimaries::DXVA_VideoPrimaries_BT470_2_SysBG),
	std::make_pair(TEXT("CIE 1931 XYZ"), DIRECTSHOW_VIDEOPRIMARIES_XYZ),
	std::make_pair(TEXT("ACES"),         DIRECTSHOW_VIDEOPRIMARIES_ACES),
};


static const std::vector<VideoConversionOverride> RENDERER_VIDEO_CONVERSION =
{
	VideoConversionOverride::VIDEOCONVERSION_NONE,
	VideoConversionOverride::VIDEOCONVERSION_V210_TO_P010
};

//
// Constructor/destructor
//


CVideoProcessorDlg::CVideoProcessorDlg():
	CDialog(CVideoProcessorDlg::IDD, nullptr)
{
	m_hIcon = AfxGetApp()->LoadIcon(IDR_MAINFRAME);
	m_livenessWatchdogStopEvent =
		CreateEvent(nullptr, TRUE, FALSE, nullptr);
	m_unifiedActionCancelEvent =
		CreateEvent(nullptr, TRUE, FALSE, nullptr);
	m_configurationChangedEvent = CreateEventW(nullptr, FALSE, FALSE,
		ConfigurationLiveApply::ChangedEventName);
	LoadDisplayRefreshRateOverrides();

	ConfigFile profileConfig;
	if (profileConfig.Load())
	{
		m_configurationSnapshot = CaptureConfigurationSnapshot(profileConfig);
		std::string profileDisplayError;
		if (!ReadProfileChangeDisplaySeconds(profileConfig,
			m_profileChangeDisplaySeconds, profileDisplayError))
		{
			m_profileChangeDisplaySeconds =
				ProfileChangeOverlay::DefaultDisplaySeconds;
			DebugLog::Log("Profile change display retained default: %s",
				profileDisplayError.c_str());
		}
		std::string shortcutPolicyError;
		if (!ReadShortcutsForegroundOnly(profileConfig,
			m_shortcutsForegroundOnly, shortcutPolicyError))
		{
			m_shortcutsForegroundOnly = false;
			DebugLog::Log("Shortcut focus policy retained default: %s",
				shortcutPolicyError.c_str());
		}
		std::string profileError;
		if (!m_profileRuntime.Initialize(profileConfig,
			GetUnifiedProfileSourceLookup(), profileError))
		{
			DebugLog::Log("Unified profile runtime disabled: %s",
				profileError.c_str());
		}
		else if (const auto snapshot = m_profileRuntime.GetSnapshot())
		{
			ApplyUnifiedProfileSnapshot(snapshot, false);
			DebugLog::Log(
				"Unified profile runtime restored generation %llu, viewport %s (%s, %s)",
				static_cast<unsigned long long>(snapshot->generation),
				snapshot->viewport.profile.c_str(),
				snapshot->viewport.screenAspect.Canonical().c_str(),
				snapshot->viewport.verticalAlignment.c_str());
		}
	}

	DeckLinkCaptureFormatPreferences deckLinkFormatPreferences;
	std::string deckLinkFormatError;
	if (profileConfig.IsLoaded() && !ReadDeckLinkCaptureFormatPreferences(
		profileConfig, deckLinkFormatPreferences, deckLinkFormatError))
		throw std::runtime_error(deckLinkFormatError);
	DebugLog::Log(
		"DeckLink capture packing preferences: rgb8=%s rgb10=%s rgb12=%s",
		DeckLinkPixelFormatName(deckLinkFormatPreferences.rgb8),
		DeckLinkPixelFormatName(deckLinkFormatPreferences.rgb10),
		DeckLinkPixelFormatName(deckLinkFormatPreferences.rgb12));
	m_blackMagicDeviceDiscoverer = new BlackMagicDeckLinkCaptureDeviceDiscoverer(
		*this, deckLinkFormatPreferences);
	m_magewellDeviceDiscoverer = MagewellBackend::CreateDiscoverer(*this);
	
	// Initialize stats overlay
	m_statsOverlay = new StatsOverlayWindow();
	m_lastStatsData = new StatsData();
}

void CVideoProcessorDlg::LoadDisplayRefreshRateOverrides()
{
	m_displayRefreshRateOverridesHz.clear();

	ConfigFile config;
	if (!config.Load() || !config.HasSection("display_refresh_rate_override"))
		return;

	const auto* values = config.GetSectionValues("display_refresh_rate_override");
	if (!values)
		return;

	for (const auto& setting : *values)
	{
		try
		{
			size_t keyLength = 0;
			const int nominalRate = std::stoi(setting.first, &keyLength);
			if (keyLength != setting.first.length() ||
				nominalRate <= 0 || nominalRate > 1000)
			{
				throw std::runtime_error("out of range");
			}

			if (ConfigFile::NormalizeName(setting.second) == "auto")
			{
				// Match [ppm_correction]: AUTO explicitly selects normal automatic
				// measurement for this nominal rate rather than an override.
				m_displayRefreshRateOverridesHz[nominalRate] = 0.0;
				DebugLog::Log(
					"Display timing override loaded: nominal %d Hz = AUTO (measurement enabled)",
					nominalRate);
				continue;
			}

			size_t valueLength = 0;
			const double overrideRate = std::stod(setting.second, &valueLength);
			if (valueLength != setting.second.length() ||
				!std::isfinite(overrideRate) ||
				overrideRate < 10.0 || overrideRate > 240.0)
			{
				throw std::runtime_error("out of range");
			}

			m_displayRefreshRateOverridesHz[nominalRate] = overrideRate;
			DebugLog::Log(
				"Display timing override loaded: nominal %d Hz = %.6f Hz",
				nominalRate, overrideRate);
		}
		catch (const std::exception&)
		{
			DebugLog::Log(
				"Display timing override ignored: invalid entry %s=%s "
				"(expected nominal integer 1-1000 = rate 10.0-240.0 or AUTO)",
				setting.first.c_str(), setting.second.c_str());
		}
	}
}

void CVideoProcessorDlg::ReloadConfiguredAccelerators()
{
	std::map<WORD, CString> shaderShortcutRules;
	std::set<WORD> shaderShortcutKeys;
	std::map<WORD, CString> displayRuleShortcutRules;
	std::map<WORD, unsigned int> rendererShortcutIndices;
	std::map<WORD, CString> unifiedProfileShortcutKeys;
	std::vector<ACCEL> configuredAccelerators;
	HACCEL candidate = CreateConfiguredAccelerators(shaderShortcutRules,
		shaderShortcutKeys, displayRuleShortcutRules,
		rendererShortcutIndices, unifiedProfileShortcutKeys,
		configuredAccelerators);
	if (!candidate)
	{
		DebugLog::Log(
			"Configuration live apply retained previous shortcuts: accelerator rebuild failed");
		return;
	}

	HACCEL previous = m_accelerator;
	m_accelerator = candidate;
	m_shaderShortcutRules = std::move(shaderShortcutRules);
	m_shaderShortcutKeys = std::move(shaderShortcutKeys);
	m_displayRuleShortcutRules = std::move(displayRuleShortcutRules);
	m_rendererShortcutIndices = std::move(rendererShortcutIndices);
	m_unifiedProfileShortcutKeys = std::move(unifiedProfileShortcutKeys);
	m_configuredAccelerators = std::move(configuredAccelerators);
	if (previous)
		DestroyAcceleratorTable(previous);
	DebugLog::Log("Configuration shortcuts applied live");
	StartGlobalShortcutObserver();
}

void CVideoProcessorDlg::StartGlobalShortcutObserver()
{
	StopGlobalShortcutObserver();
	const bool enableAllBackgroundShortcuts =
		ConfigurationLiveApply::ShouldEnableBackgroundShortcuts(
		m_interfaceMode == ApplicationInterface::Mode::Modern, m_hideUI,
		m_shortcutsForegroundOnly);
	std::vector<ACCEL> observedAccelerators = m_configuredAccelerators;
	const bool sameProcessOnly = !enableAllBackgroundShortcuts &&
		m_shortcutsForegroundOnly;
	if (sameProcessOnly)
	{
		observedAccelerators.erase(std::remove_if(observedAccelerators.begin(),
			observedAccelerators.end(), [](const ACCEL& accelerator)
			{
				return accelerator.cmd != ID_COMMAND_CONFIG_EDITOR;
			}), observedAccelerators.end());
	}
	if ((!enableAllBackgroundShortcuts && !sameProcessOnly) ||
		!GetSafeHwnd() || observedAccelerators.empty())
	{
		DebugLog::Log(
			"Background shortcut observer suppressed: modern=%d noui=%d foreground_only=%d config_only=%d",
			m_interfaceMode == ApplicationInterface::Mode::Modern ? 1 : 0,
			m_hideUI ? 1 : 0, m_shortcutsForegroundOnly ? 1 : 0,
			sameProcessOnly ? 1 : 0);
		return;
	}

	const bool observerStarted = GlobalShortcutObserver::Start(GetSafeHwnd(),
		observedAccelerators, sameProcessOnly);
	DebugLog::Log(
		"Background shortcut observer %s (%zu bindings, config_only=%d)",
		observerStarted ? "started" : "unavailable",
		observedAccelerators.size(), sameProcessOnly ? 1 : 0);
}

void CVideoProcessorDlg::StopGlobalShortcutObserver()
{
	if (GlobalShortcutObserver::IsRunning())
		DebugLog::Log("Background shortcut observer stopped");
	GlobalShortcutObserver::Stop();
}

LRESULT CVideoProcessorDlg::OnConfigurationEditorHotkey(
	WPARAM wParam, LPARAM)
{
	if (wParam == CONFIGURATION_EDITOR_HOTKEY_ID)
		ToggleConfigurationEditor();
	return 0;
}

void CVideoProcessorDlg::ToggleConfigurationEditor()
{
	HWND editor = VisibleAssociatedConfigurationEditor();
	if (!editor)
	{
		editor = FindConfigurationEditorForCurrentInstallation();
		TrackConfigurationEditor(editor);
		editor = VisibleAssociatedConfigurationEditor();
	}
	const bool visible = editor && ::IsWindowVisible(editor);
	DWORD foregroundProcessId = 0;
	const HWND foreground = ::GetForegroundWindow();
	if (foreground)
		::GetWindowThreadProcessId(foreground, &foregroundProcessId);
	const bool editorOwnsForeground = visible &&
		m_configurationEditorProcessId != 0 &&
		foregroundProcessId == m_configurationEditorProcessId;
	const auto action = ConfigurationLiveApply::ResolveConfigurationEditorToggle(
		visible, editorOwnsForeground,
		m_configurationEditorActivationPending);
	DebugLog::Log(
		"Configuration editor toggle requested: editor=%p visible=%d foreground=%p foreground_pid=%lu editor_pid=%lu pending=%d action=%d",
		reinterpret_cast<void*>(editor), visible ? 1 : 0,
		reinterpret_cast<void*>(foreground), foregroundProcessId,
		m_configurationEditorProcessId,
		m_configurationEditorActivationPending ? 1 : 0,
		static_cast<int>(action));
	// This shortcut intentionally always reveals and activates Config. Closing
	// the editor remains a direct editor/tray action, never a side effect of
	// trying to bring it in front of a fullscreen video surface.
	OnCommandConfigEditor();
}

HWND CVideoProcessorDlg::ConfigurationEditorOwner()
{
	// Renderer targets are destroyed and recreated during capture and renderer
	// switches. Config needs a stable owner even when no renderer exists.
	return GetSafeHwnd();
}

void CVideoProcessorDlg::TrackConfigurationEditor(HWND editor)
{
	if (!editor || !::IsWindow(editor))
	{
		if (m_configurationEditorHwnd &&
			!::IsWindow(m_configurationEditorHwnd))
		{
			DebugLog::Log(
				"Configuration editor association cleared hwnd=%p pid=%lu",
				reinterpret_cast<void*>(m_configurationEditorHwnd),
				m_configurationEditorProcessId);
			m_configurationEditorHwnd = nullptr;
			m_configurationEditorProcessId = 0;
		}
		return;
	}
	DWORD processId = 0;
	::GetWindowThreadProcessId(editor, &processId);
	if (editor == m_configurationEditorHwnd &&
		processId == m_configurationEditorProcessId)
		return;
	m_configurationEditorHwnd = editor;
	m_configurationEditorProcessId = processId;
	DebugLog::Log(
		"Configuration editor associated hwnd=%p pid=%lu owner=%p",
		reinterpret_cast<void*>(editor), processId,
		reinterpret_cast<void*>(ConfigurationEditorOwner()));
}

HWND CVideoProcessorDlg::VisibleAssociatedConfigurationEditor() const
{
	if (!m_configurationEditorHwnd || !m_configurationEditorProcessId ||
		!IsConfigurationEditorTopLevel(m_configurationEditorHwnd,
			m_configurationEditorProcessId, false) ||
		!::IsWindowVisible(m_configurationEditorHwnd))
	{
		return nullptr;
	}
	return m_configurationEditorHwnd;
}

LRESULT CVideoProcessorDlg::OnConfigurationEditorAssociation(
	WPARAM wParam, LPARAM lParam)
{
	const DWORD advertisedProcessId = static_cast<DWORD>(wParam);
	const HWND advertisedWindow = reinterpret_cast<HWND>(lParam);
	if (!advertisedProcessId ||
		!IsConfigurationEditorTopLevel(advertisedWindow,
			advertisedProcessId, false))
	{
		DebugLog::Log(
			"Configuration editor association rejected: hwnd=%p pid=%lu reason=invalid-top-level-or-class",
			reinterpret_cast<void*>(advertisedWindow), advertisedProcessId);
		return 0;
	}
	const HWND previousWindow = m_configurationEditorHwnd;
	const DWORD previousProcessId = m_configurationEditorProcessId;
	TrackConfigurationEditor(advertisedWindow);
	PublishConfigurationEditorPresentationTarget(advertisedWindow);
	DebugLog::Log(
		"Configuration editor association advertised: previous=%p/%lu current=%p/%lu visible=%d ack=1",
		reinterpret_cast<void*>(previousWindow), previousProcessId,
		reinterpret_cast<void*>(advertisedWindow), advertisedProcessId,
		::IsWindowVisible(advertisedWindow) ? 1 : 0);
	if (ConfigurationLiveApply::ShouldRetryRevealForAssociation(
		m_configurationEditorActivationPending, true) &&
		!m_configurationEditorRevealAcknowledged)
	{
		// The editor is synchronously waiting for this Association acknowledgement.
		// Queue the reciprocal Activate request so its UI thread can return to the
		// native event loop before VP sends it.
		::PostMessage(GetSafeHwnd(), WM_COMMAND,
			MAKEWPARAM(ID_COMMAND_CONFIG_EDITOR, 0), 0);
		DebugLog::Log(
			"Configuration editor pending reveal resumed by current association: hwnd=%p pid=%lu",
			reinterpret_cast<void*>(advertisedWindow), advertisedProcessId);
	}
	return 1;
}

bool CVideoProcessorDlg::PublishConfigurationEditorPresentationTarget(
	HWND editor)
{
	if (!editor || !::IsWindow(editor))
		return false;
	const HWND fullscreenTarget = m_fullScreenVideoWindow &&
		::IsWindow(m_fullScreenVideoWindow->GetHWND()) ?
		m_fullScreenVideoWindow->GetHWND() : nullptr;
	const HWND windowedTarget =
		::IsWindow(m_windowedVideoWindow.GetSafeHwnd()) ?
		m_windowedVideoWindow.GetSafeHwnd() : nullptr;
	HWND target = reinterpret_cast<HWND>(
		ConfigurationLiveApply::SelectConfigurationEditorPresentationTarget(
			m_rendererFullscreenCheck.GetCheck() != FALSE,
			reinterpret_cast<uintptr_t>(fullscreenTarget),
			::IsWindow(m_rendererTargetHwnd) ?
				reinterpret_cast<uintptr_t>(m_rendererTargetHwnd) : 0,
			reinterpret_cast<uintptr_t>(windowedTarget)));
	if (target && ::IsWindow(target))
		target = ::GetAncestor(target, GA_ROOT);
	if (!target || !::IsWindow(target))
		target = GetSafeHwnd();
	DWORD targetProcessId = 0;
	if (target)
		::GetWindowThreadProcessId(target, &targetProcessId);
	if (!ConfigurationLiveApply::IsValidatedPresentationTargetProcess(
		GetCurrentProcessId(), targetProcessId,
		target && ::IsWindow(target)))
	{
		DebugLog::Log(
			"Configuration editor presentation target skipped: editor=%p target=%p target_pid=%lu vp_pid=%lu",
			reinterpret_cast<void*>(editor), reinterpret_cast<void*>(target),
			targetProcessId, GetCurrentProcessId());
		return false;
	}
	static const UINT targetMessage = ::RegisterWindowMessageW(
		L"VideoProcessor.ConfigEditor.PresentationTarget.v2");
	static const UINT acknowledgementEndpointMessage =
		::RegisterWindowMessageW(
			L"VideoProcessor.ConfigEditor.PresentationTargetAckEndpoint.v1");
	const HWND acknowledgementEndpoint = GetSafeHwnd();
	if (!targetMessage || !acknowledgementEndpointMessage ||
		!acknowledgementEndpoint || !::IsWindow(acknowledgementEndpoint))
		return false;
	const ULONGLONG now = GetTickCount64();
	if (editor == m_configurationEditorPresentationEditor &&
		target == m_configurationEditorPresentationTarget &&
		m_configurationEditorPresentationRequired != 0)
	{
		if (m_configurationEditorPresentationAcknowledged ==
			m_configurationEditorPresentationRequired)
		{
			return true;
		}
		if (m_configurationEditorPresentationQueuedTick != 0 &&
			now - m_configurationEditorPresentationQueuedTick < 1500)
		{
			return true;
		}
	}
	uint32_t sequence = ++m_configurationEditorPresentationSequence;
	if (sequence == 0)
		sequence = ++m_configurationEditorPresentationSequence;
	const WPARAM request =
		(static_cast<WPARAM>(sequence) << 32) |
		static_cast<WPARAM>(GetCurrentProcessId());
	const BOOL endpointQueued = ::PostMessageW(editor,
		acknowledgementEndpointMessage,
		static_cast<WPARAM>(GetCurrentProcessId()),
		reinterpret_cast<LPARAM>(acknowledgementEndpoint));
	if (!endpointQueued)
	{
		DebugLog::Log(
			"Configuration editor presentation acknowledgement endpoint queue failed: editor=%p endpoint=%p error=%lu",
			reinterpret_cast<void*>(editor),
			reinterpret_cast<void*>(acknowledgementEndpoint), GetLastError());
		return false;
	}
	const BOOL queued = ::PostMessageW(editor, targetMessage, request,
		reinterpret_cast<LPARAM>(target));
	if (!queued)
	{
		DebugLog::Log(
			"Configuration editor presentation target queue failed: editor=%p target=%p target_pid=%lu sequence=%u error=%lu",
			reinterpret_cast<void*>(editor), reinterpret_cast<void*>(target),
			targetProcessId, sequence, GetLastError());
		return false;
	}
	m_configurationEditorPresentationRequired = sequence;
	m_configurationEditorPresentationEditor = editor;
	m_configurationEditorPresentationTarget = target;
	m_configurationEditorPresentationQueuedTick = now;
	m_configurationEditorPresentationTimeoutLogged = false;
	DebugLog::Log(
		"Configuration editor presentation target queued: editor=%p target=%p target_pid=%lu monitor=%p sequence=%u queued=1 acknowledgement=awaiting",
		reinterpret_cast<void*>(editor), reinterpret_cast<void*>(target),
		targetProcessId,
		reinterpret_cast<void*>(::MonitorFromWindow(
			target, MONITOR_DEFAULTTONEAREST)), sequence);
	return true;
}

LRESULT CVideoProcessorDlg::OnConfigurationEditorPresentationTargetAcknowledgement(
	WPARAM wParam, LPARAM lParam)
{
	const uint32_t sequence = static_cast<uint32_t>(wParam);
	const HWND acknowledgedEditor = reinterpret_cast<HWND>(lParam);
	if (sequence == 0 ||
		sequence != m_configurationEditorPresentationRequired ||
		acknowledgedEditor != m_configurationEditorPresentationEditor)
	{
		DebugLog::Log(
			"Configuration editor presentation target acknowledgement ignored: sequence=%u required=%u editor=%p expected=%p",
			sequence, m_configurationEditorPresentationRequired,
			reinterpret_cast<void*>(acknowledgedEditor),
			reinterpret_cast<void*>(m_configurationEditorPresentationEditor));
		return 0;
	}
	if (!m_configurationEditorPresentationEditor ||
		!::IsWindow(m_configurationEditorPresentationEditor) ||
		!IsConfigurationEditorTopLevel(
			m_configurationEditorPresentationEditor,
			m_configurationEditorProcessId, false) ||
		!m_configurationEditorPresentationTarget ||
		!::IsWindow(m_configurationEditorPresentationTarget))
	{
		DebugLog::Log(
			"Configuration editor presentation target acknowledgement rejected: sequence=%u editor=%p target=%p reason=stale-window",
			sequence,
			reinterpret_cast<void*>(m_configurationEditorPresentationEditor),
			reinterpret_cast<void*>(m_configurationEditorPresentationTarget));
		return 0;
	}
	m_configurationEditorPresentationAcknowledged = sequence;
	m_configurationEditorPresentationQueuedTick = 0;
	m_configurationEditorPresentationTimeoutLogged = false;
	DebugLog::Log(
		"Configuration editor presentation target acknowledged: editor=%p target=%p sequence=%u accepted=1",
		reinterpret_cast<void*>(m_configurationEditorPresentationEditor),
		reinterpret_cast<void*>(m_configurationEditorPresentationTarget), sequence);
	RequestConfigurationEditorOneShotReassert(
		m_configurationEditorPresentationEditor,
		m_configurationEditorPresentationTarget);
	return 1;
}

bool CVideoProcessorDlg::RequestConfigurationEditorOneShotReassert(
	HWND editor, HWND presentationTarget)
{
	if (!editor || !::IsWindow(editor) || !presentationTarget ||
		!::IsWindow(presentationTarget))
	{
		return false;
	}
	DWORD targetProcessId = 0;
	::GetWindowThreadProcessId(presentationTarget, &targetProcessId);
	if (!ConfigurationLiveApply::IsValidatedPresentationTargetProcess(
		GetCurrentProcessId(), targetProcessId, true))
	{
		return false;
	}
	static const UINT reassertMessage = ::RegisterWindowMessageW(
		L"VideoProcessor.ConfigEditor.Reassert.v1");
	if (!reassertMessage)
		return false;
	const BOOL posted = ::PostMessageW(editor, reassertMessage,
		static_cast<WPARAM>(GetCurrentProcessId()),
		reinterpret_cast<LPARAM>(presentationTarget));
	DebugLog::Log(
		"Configuration editor one-shot reassert requested: editor=%p target=%p posted=%d",
		reinterpret_cast<void*>(editor),
		reinterpret_cast<void*>(presentationTarget), posted ? 1 : 0);
	return posted != FALSE;
}

bool CVideoProcessorDlg::RequestConfigurationEditorReveal(HWND editor)
{
	DWORD editorProcessId = 0;
	if (editor)
		::GetWindowThreadProcessId(editor, &editorProcessId);
	if (!editorProcessId)
		return false;

	HWND target = editor;
	if (m_configurationEditorProcessId == editorProcessId &&
		IsConfigurationEditorTopLevel(m_configurationEditorHwnd,
			editorProcessId, false))
		target = m_configurationEditorHwnd;

	DWORD_PTR acknowledgement = 0;
	bool messageDelivered = false;
	PublishConfigurationEditorPresentationTarget(target);
	if (SendConfigurationEditorRevealOnce(target,
		ConfigurationEditorOwner(), GetCurrentProcessId(), messageDelivered,
		acknowledgement))
	{
		TrackConfigurationEditor(target);
		return true;
	}

	// Qt may recreate its native main-window HWND during transient-owner or
	// popup transitions. An old HWND can remain valid and accept the message
	// while no longer hosting ConfigEditorWindow::nativeEvent (ack=0). Rediscover
	// a current same-process Qt top level and retry exactly once.
	if (!ConfigurationLiveApply::ShouldRediscoverConfigurationEditor(
		messageDelivered, acknowledgement, false))
		return false;
	const HWND rediscovered = FindConfigurationEditorForProcess(
		editorProcessId, target);
	if (!rediscovered)
	{
		DebugLog::Log(
			"Configuration editor reveal rediscovery failed: stale=%p pid=%lu first_ack=%llu",
			reinterpret_cast<void*>(target), editorProcessId,
			static_cast<unsigned long long>(acknowledgement));
		return false;
	}
	TrackConfigurationEditor(rediscovered);
	PublishConfigurationEditorPresentationTarget(rediscovered);
	DWORD_PTR retryAcknowledgement = 0;
	bool retryDelivered = false;
	const bool acknowledged = SendConfigurationEditorRevealOnce(rediscovered,
		ConfigurationEditorOwner(), GetCurrentProcessId(),
		retryDelivered, retryAcknowledgement);
	DebugLog::Log(
		"Configuration editor reveal rediscovered: stale=%p current=%p pid=%lu first_ack=%llu retry_ack=%llu success=%d",
		reinterpret_cast<void*>(target),
		reinterpret_cast<void*>(rediscovered), editorProcessId,
		static_cast<unsigned long long>(acknowledgement),
		static_cast<unsigned long long>(retryAcknowledgement),
		acknowledged ? 1 : 0);
	return acknowledged;
}

void CVideoProcessorDlg::UpdateConfigurationEditorModal()
{
	// Recurring Config lease/polling was removed. Cold-start reveal resumes once
	// from Association.v1; explicit shortcut activation is dispatched once.
	return;
#if 0
	// Config is a separate Qt application with its own tray lifetime and
	// native owner association. VP must not repeatedly retarget, raise, or model
	// every visible Config window as a cross-process modal dialog: the hidden
	// warm instance can briefly be visible during startup, and that loop caused
	// the reported activation/hang behavior. This timer performs one bounded
	// activation only after an explicit VP command; VP itself remains enabled.
	constexpr ULONGLONG revealTimeoutMs = 20000;
	constexpr ULONGLONG revealRetryIntervalMs = 500;
	constexpr ULONGLONG foregroundFallbackDelayMs = 5000;
	const ULONGLONG now = ::GetTickCount64();
	const ULONGLONG elapsed = m_configurationEditorRevealStartedTick == 0 ? 0 :
		now - m_configurationEditorRevealStartedTick;
	HWND editor = VisibleAssociatedConfigurationEditor();
	if (!editor)
	{
		editor = FindConfigurationEditorForCurrentInstallation();
		TrackConfigurationEditor(editor);
		editor = VisibleAssociatedConfigurationEditor();
	}
	const bool visible = editor && IsWindow(editor) && ::IsWindowVisible(editor);
	if (!visible && m_fullscreenActivationDeferredForConfigurationEditor)
	{
		const HWND fullscreen = m_fullScreenVideoWindow ?
			m_fullScreenVideoWindow->GetHWND() : nullptr;
		DWORD foregroundProcessId = 0;
		const HWND foreground = ::GetForegroundWindow();
		if (foreground)
			::GetWindowThreadProcessId(foreground, &foregroundProcessId);
		const bool mayActivate = ConfigurationLiveApply::MayActivateFullscreen(
			GetCurrentProcessId(), foregroundProcessId, foreground != nullptr);
		const bool execute = ConfigurationLiveApply::
			ShouldExecuteDeferredPresentationActivation(
				true, false, m_rendererFullscreenCheck.GetCheck() != FALSE,
				fullscreen && ::IsWindow(fullscreen),
				fullscreen && ::IsIconic(fullscreen), mayActivate);
		m_fullscreenActivationDeferredForConfigurationEditor = false;
		m_configurationEditorOwnedForegroundBeforePresentation = false;
		if (execute)
			::ShowWindow(fullscreen, SW_RESTORE);
		DebugLog::Log(
			"Fullscreen activation deferred by Config resolved: execute=%d target=%p requested=%d iconic=%d foreground=%p",
			execute ? 1 : 0, reinterpret_cast<void*>(fullscreen),
			m_rendererFullscreenCheck.GetCheck() != FALSE ? 1 : 0,
			fullscreen && ::IsIconic(fullscreen) ? 1 : 0,
			reinterpret_cast<void*>(foreground));
	}
	if (!visible)
		m_configurationEditorOwnedForegroundBeforePresentation = false;
	if (!m_configurationEditorActivationPending &&
		!m_configurationEditorFullscreenWasTopmost &&
		!m_fullscreenActivationDeferredForConfigurationEditor)
		return;
	const auto outcome = ConfigurationLiveApply::
		ResolveConfigurationEditorReveal(
			m_configurationEditorActivationPending,
			m_configurationEditorRevealAcknowledged, visible, elapsed,
			revealTimeoutMs);
	if (outcome == ConfigurationLiveApply::
		ConfigurationEditorRevealOutcome::Complete)
	{
		DebugLog::Log(
			"Configuration editor durable reveal complete: hwnd=%p pid=%lu elapsed_ms=%llu attempts=%u association_ack=1 visible=1",
			reinterpret_cast<void*>(m_configurationEditorHwnd),
			m_configurationEditorProcessId,
			static_cast<unsigned long long>(elapsed),
			m_configurationEditorActivationAttempts);
		m_configurationEditorActivationPending = false;
		m_configurationEditorActivationAttempts = 0;
		m_configurationEditorFallbackLaunched = false;
		m_configurationEditorRevealAcknowledged = false;
		m_configurationEditorActivationAcknowledgedTick = 0;
		m_configurationEditorForegroundFallbackAttempted = false;
		m_configurationEditorRevealStartedTick = 0;
		m_configurationEditorLastRevealAttemptTick = 0;
		return;
	}
	if (outcome == ConfigurationLiveApply::
		ConfigurationEditorRevealOutcome::Expired)
	{
		DebugLog::Log(
			"Configuration editor durable reveal expired: hwnd=%p pid=%lu elapsed_ms=%llu attempts=%u acknowledged=%d visible=%d launch_attempted=%d foreground_fallback=%d",
			reinterpret_cast<void*>(m_configurationEditorHwnd),
			m_configurationEditorProcessId,
			static_cast<unsigned long long>(elapsed),
			m_configurationEditorActivationAttempts,
			m_configurationEditorRevealAcknowledged ? 1 : 0,
			visible ? 1 : 0,
			m_configurationEditorFallbackLaunched ? 1 : 0,
			m_configurationEditorForegroundFallbackAttempted ? 1 : 0);
		m_configurationEditorActivationPending = false;
		m_configurationEditorActivationAttempts = 0;
		m_configurationEditorFallbackLaunched = false;
		m_configurationEditorRevealAcknowledged = false;
		m_configurationEditorActivationAcknowledgedTick = 0;
		m_configurationEditorForegroundFallbackAttempted = false;
		m_configurationEditorRevealStartedTick = 0;
		m_configurationEditorLastRevealAttemptTick = 0;
		return;
	}
	if (!m_configurationEditorActivationPending)
	{
		return;
	}

	constexpr ULONGLONG acknowledgementGraceMs = 1500;
	const bool retryIntervalReady =
		m_configurationEditorLastRevealAttemptTick == 0 ||
		now - m_configurationEditorLastRevealAttemptTick >=
			revealRetryIntervalMs;
	const ULONGLONG elapsedSinceAcknowledgement =
		m_configurationEditorActivationAcknowledgedTick == 0 ? 0 :
		now - m_configurationEditorActivationAcknowledgedTick;
	if (editor && ConfigurationLiveApply::
		ShouldRetryConfigurationEditorActivate(
			m_configurationEditorActivationPending,
			m_configurationEditorRevealAcknowledged,
			elapsedSinceAcknowledgement, acknowledgementGraceMs,
			retryIntervalReady))
	{
		++m_configurationEditorActivationAttempts;
		m_configurationEditorLastRevealAttemptTick = now;
		if (RequestConfigurationEditorReveal(editor))
		{
			m_configurationEditorRevealAcknowledged = true;
			m_configurationEditorActivationAcknowledgedTick = now;
		}
	}

	// This is intentionally a one-shot last resort. Failure does not consume
	// the durable intent; a later Association advertisement can still complete
	// the original request before the overall deadline.
	if (visible && !m_configurationEditorRevealAcknowledged &&
		!m_configurationEditorForegroundFallbackAttempted &&
		elapsed >= foregroundFallbackDelayMs)
	{
		m_configurationEditorForegroundFallbackAttempted = true;
		DebugLog::Log(
			"Configuration editor foreground fallback: editor=%p elapsed_ms=%llu action=nonactivating-flash pending_retained=1",
			reinterpret_cast<void*>(editor),
			static_cast<unsigned long long>(elapsed));
	}
#endif
}

namespace
{
using ConfigurationRpcProtocol::Frame;
using ConfigurationRpcProtocol::Operation;

Frame ConfigurationRpcError(uint16_t operation, const std::string& message)
{
	Frame response;
	response.operation = static_cast<uint16_t>(operation |
		ConfigurationRpcProtocol::ResponseFlag |
		ConfigurationRpcProtocol::ErrorFlag);
	ConfigurationRpcProtocol::WriteString(response.payload, message);
	return response;
}

std::wstring ConfigurationRpcWidePath(const std::string& narrow)
{
	if (narrow.empty()) return {};
	const int length = MultiByteToWideChar(CP_ACP, 0, narrow.c_str(),
		static_cast<int>(narrow.size()), nullptr, 0);
	if (length <= 0) return {};
	std::wstring result(static_cast<size_t>(length), L'\0');
	if (MultiByteToWideChar(CP_ACP, 0, narrow.c_str(),
		static_cast<int>(narrow.size()), &result[0], length) != length)
		return {};
	return result;
}

std::string ConfigurationRpcUtf8(const std::wstring& wide)
{
	if (wide.empty()) return {};
	const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
		static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
	if (length <= 0) return {};
	std::string result(static_cast<size_t>(length), '\0');
	if (WideCharToMultiByte(CP_UTF8, 0, wide.data(),
		static_cast<int>(wide.size()), &result[0], length, nullptr, nullptr) != length)
		return {};
	return result;
}

bool ConfigurationRpcWriteWideList(std::vector<uint8_t>& output,
	const std::vector<std::wstring>& values)
{
	if (values.size() > 1024) return false;
	ConfigurationRpcProtocol::Write32(output,
		static_cast<uint32_t>(values.size()));
	for (const auto& value : values)
		if (!ConfigurationRpcProtocol::WriteString(output,
			ConfigurationRpcUtf8(value))) return false;
	return true;
}

std::vector<std::wstring> ConfigurationRpcLuts(const std::wstring& path)
{
	std::vector<std::wstring> result;
	const size_t separator = path.find_last_of(L"\\/");
	if (separator == std::wstring::npos) return result;
	const std::wstring search = path.substr(0, separator + 1) +
		L"luts\\*.cube";
	WIN32_FIND_DATAW found{};
	const HANDLE handle = FindFirstFileW(search.c_str(), &found);
	if (handle == INVALID_HANDLE_VALUE) return result;
	do
	{
		if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
			result.size() < 1024)
			result.push_back(L"luts/" + std::wstring(found.cFileName));
	} while (FindNextFileW(handle, &found));
	FindClose(handle);
	std::sort(result.begin(), result.end());
	return result;
}

struct ConfigurationRpcRemoveStage
{
	std::wstring path;
	~ConfigurationRpcRemoveStage()
	{
		if (!path.empty()) DeleteFileW(path.c_str());
	}
};
}

LRESULT CVideoProcessorDlg::OnConfigurationRpcRequest(WPARAM id, LPARAM)
{
	const auto pending = m_configurationRpcServer.TakePending(
		static_cast<uint64_t>(id));
	if (!pending) return 0;
	pending->response = HandleConfigurationRpc(pending->request);
	m_configurationRpcServer.Complete(pending);
	return 0;
}

ConfigurationRpcProtocol::Frame CVideoProcessorDlg::HandleConfigurationRpc(
	const Frame& request)
{
	using namespace ConfigurationRpcProtocol;
	const uint16_t operation = request.operation;
	if (operation != static_cast<uint16_t>(Operation::GetConfig) &&
		operation != static_cast<uint16_t>(Operation::GetCapabilities) &&
		operation != static_cast<uint16_t>(Operation::ApplyConfig) &&
		operation != static_cast<uint16_t>(Operation::SelectProfile) &&
		operation != static_cast<uint16_t>(Operation::RunAction))
		return ConfigurationRpcError(operation, "Unsupported RPC operation.");
	if (m_wantToTerminate)
		return ConfigurationRpcError(operation, "VideoProcessor is stopping.");
	if (request.payload.size() < 2 ||
		Read16(request.payload.data()) != ConfigurationCompatibilityVersion)
		return ConfigurationRpcError(operation,
			"This Config UI uses an incompatible configuration model. Update VP and Config UI together.");
	if ((operation == static_cast<uint16_t>(Operation::GetConfig) ||
		operation == static_cast<uint16_t>(Operation::GetCapabilities)) &&
		request.payload.size() != 2)
		return ConfigurationRpcError(operation,
			"This RPC operation does not accept a request body.");

	if (operation == static_cast<uint16_t>(Operation::SelectProfile))
	{
		size_t cursor = 2;
		std::string group, profile, error;
		if (!ReadString(request.payload, cursor, group) || group.empty() ||
			group.size() > 64 || !ReadString(request.payload, cursor, profile) ||
			profile.empty() || profile.size() > 64 ||
			request.payload.size() - cursor != 1 || request.payload[cursor] > 1)
			return ConfigurationRpcError(operation, "Invalid profile selection request.");
		UnifiedProfileRuntime::SelectionResult result;
		if (!m_profileRuntime.SelectProfile(group, profile,
			request.payload[cursor] != 0, GetUnifiedProfileSourceLookup(),
			result, error))
			return ConfigurationRpcError(operation, error);
		ApplyUnifiedProfileSelection(result, "config-ui:" + group + "." + profile,
			ProfileSelectionOrigin::Manual);
		Frame response;
		response.operation = static_cast<uint16_t>(operation | ResponseFlag);
		return response;
	}
	if (operation == static_cast<uint16_t>(Operation::RunAction))
	{
		size_t cursor = 2;
		std::string name, error;
		if (!ReadString(request.payload, cursor, name) || name.empty() ||
			name.size() > 64 || cursor != request.payload.size())
			return ConfigurationRpcError(operation, "Invalid action request.");
		UnifiedProfileRuntime::ActionInvocation invocation;
		if (!m_profileRuntime.PrepareManualAction(name, invocation, error))
			return ConfigurationRpcError(operation, error);
		if (!m_unifiedActionCancelEvent ||
			!IsUnifiedActionRendererSelected(invocation.action))
			return ConfigurationRpcError(operation,
				"Action cannot run for the selected VP renderer.");
		ScheduleUnifiedProfileActions({ invocation });
		Frame response;
		response.operation = static_cast<uint16_t>(operation | ResponseFlag);
		return response;
	}

	ConfigFile active;
	if (!active.Load(ConfigFile::DEFAULT_FILENAME, ConfigFile::ReadPolicy::Fresh) ||
		active.GetLoadedPath().empty())
		return ConfigurationRpcError(operation,
			"VideoProcessor could not read its active configuration.");
	const std::string activePath = active.GetLoadedPath();
	const std::wstring widePath = ConfigurationRpcWidePath(activePath);
	if (widePath.empty())
		return ConfigurationRpcError(operation,
			"VideoProcessor could not resolve its configuration path.");

	Frame response;
	response.operation = static_cast<uint16_t>(operation | ResponseFlag);
	if (operation == static_cast<uint16_t>(Operation::GetCapabilities))
	{
		Write16(response.payload, ConfigurationCompatibilityVersion);
		if (!WriteString(response.payload, ConfigurationRpcUtf8(VERSION_DESCRIBE)))
			return ConfigurationRpcError(operation,
				"VideoProcessor version exceeded the RPC limit.");
		const auto devices = ConfigurationDiscovery::CaptureDeviceNames();
		if (!ConfigurationRpcWriteWideList(response.payload, devices))
			return ConfigurationRpcError(operation, "Too many capture devices.");
		Write32(response.payload, static_cast<uint32_t>(devices.size()));
		for (const auto& device : devices)
		{
			if (!WriteString(response.payload, ConfigurationRpcUtf8(device)) ||
				!ConfigurationRpcWriteWideList(response.payload,
					ConfigurationDiscovery::CaptureConnectionNames(device)))
				return ConfigurationRpcError(operation,
					"Capture connection list exceeded the RPC limit.");
		}
		if (!ConfigurationRpcWriteWideList(response.payload,
			ConfigurationDiscovery::ActiveMonitorNames()) ||
			!ConfigurationRpcWriteWideList(response.payload,
				ConfigurationDiscovery::RendererNames(true)) ||
			!ConfigurationRpcWriteWideList(response.payload,
				ConfigurationDiscovery::RendererNames(false)) ||
			!ConfigurationRpcWriteWideList(response.payload,
				ConfigurationRpcLuts(widePath)))
			return ConfigurationRpcError(operation,
				"Capabilities exceeded the RPC limit.");
		return response;
	}

	ConfigEditorCore::ConfigDocument document;
	std::wstring error;
	if (!document.Load(widePath, error) || !document.existedAtLoad)
		return ConfigurationRpcError(operation,
			"VideoProcessor could not read its configuration document.");
	if (operation == static_cast<uint16_t>(Operation::GetConfig))
	{
		if (!WriteString(response.payload, ConfigurationRpcUtf8(widePath)) ||
			!WriteString(response.payload, document.loadedBytes))
			return ConfigurationRpcError(operation,
				"Configuration exceeds the RPC document limit.");
		return response;
	}

	size_t cursor = 2;
	std::string baseline;
	std::string candidate;
	if (!ReadString(request.payload, cursor, baseline) ||
		!ReadString(request.payload, cursor, candidate) ||
		cursor != request.payload.size())
		return ConfigurationRpcError(operation,
			"ApplyConfig requires one baseline and one candidate document.");
	if (baseline != document.loadedBytes)
		return ConfigurationRpcError(operation,
			"The target configuration changed after it was opened. Refresh and review before applying.");
	document.ReplaceContents(candidate);
	if (!ConfigEditorCore::ValidateCandidate(document, error))
		return ConfigurationRpcError(operation, ConfigurationRpcUtf8(error));

	const std::wstring stagePath = widePath + L".vpconfig-rpc-stage." +
		std::to_wstring(GetCurrentProcessId()) + L"." +
		std::to_wstring(GetTickCount64()) + L".tmp";
	const HANDLE stage = CreateFileW(stagePath.c_str(), GENERIC_WRITE, 0,
		nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (stage == INVALID_HANDLE_VALUE)
		return ConfigurationRpcError(operation,
			"Could not create a target-side staging file.");
	ConfigurationRpcRemoveStage removeStage{ stagePath };
	DWORD written = 0;
	const BOOL wrote = WriteFile(stage, candidate.data(),
		static_cast<DWORD>(candidate.size()), &written, nullptr);
	const BOOL flushed = wrote && written == candidate.size() &&
		FlushFileBuffers(stage);
	CloseHandle(stage);
	if (!flushed)
		return ConfigurationRpcError(operation,
			"Could not write the target-side staging file.");
	const int pathLength = WideCharToMultiByte(CP_ACP, 0, stagePath.c_str(),
		-1, nullptr, 0, nullptr, nullptr);
	std::string narrowStage(static_cast<size_t>(std::max(0, pathLength)), '\0');
	if (pathLength <= 1 || !WideCharToMultiByte(CP_ACP, 0,
		stagePath.c_str(), -1, &narrowStage[0], pathLength,
		nullptr, nullptr))
		return ConfigurationRpcError(operation,
			"Could not resolve the target-side staging path.");
	narrowStage.pop_back();
	if (!StageSavedConfiguration("editor-apply", false,
		narrowStage, activePath))
	{
		ClearStagedConfiguration();
		return ConfigurationRpcError(operation,
			"VideoProcessor rejected the candidate during runtime staging. Review target logs and settings.");
	}
	const auto action = m_stagedConfigurationAction;
	ConfigEditorCore::SaveResult saved;
	if (!ConfigEditorCore::SaveSafely(document, saved, error))
	{
		ClearStagedConfiguration();
		return ConfigurationRpcError(operation, ConfigurationRpcUtf8(error));
	}
	if (!ApplySavedConfiguration(true))
		return ConfigurationRpcError(operation,
			"The configuration was saved, but VideoProcessor could not publish the requested runtime change. Refresh the target before retrying.");
	WriteString(response.payload, ActionLabel(action));
	response.payload.push_back(action == ConfigurationApplyPolicy::Action::SaveOnly ?
		0 : action == ConfigurationApplyPolicy::Action::RestartCapture ||
			action == ConfigurationApplyPolicy::Action::RestartRenderer ||
			action == ConfigurationApplyPolicy::Action::ResetQueues ? 2 : 1);
	return response;
}

bool CVideoProcessorDlg::ApplySavedConfiguration(bool alreadyStaged)
{
	if (!alreadyStaged && !StageSavedConfiguration("editor-apply", false))
		return false;
    // Preserve explicit intent before publication clears the staging fields.
    const auto loggingConfig = m_stagedLoggingChanged ? m_stagedConfiguration : nullptr;
    const bool reloadCalibrationLut = m_stagedEditorApply &&
        m_stagedConfigurationAction != ConfigurationApplyPolicy::Action::ApplyLogging &&
        m_stagedConfigurationAction != ConfigurationApplyPolicy::Action::ApplyState;
    const auto acceptedAction = m_stagedConfigurationAction;
	// The target is read when a fullscreen host is created, so publish an
	// accepted monitor change before any renderer transition. This preserves the
	// current presentation state while making the next fullscreen entry use the
	// newly saved monitor.
	PublishStagedFullscreenMonitorSelection();

	switch (m_stagedConfigurationAction)
	{
	case ConfigurationApplyPolicy::Action::RestartCapture:
	{
		const bool replaceShortcuts = m_stagedShortcutsChanged;
		if (!PublishStagedConfiguration(replaceShortcuts)) return false;
		DebugLog::Log(
			"Configuration transaction accepted: action=restart-capture state=published shortcuts=%s",
			replaceShortcuts ? "replaced" : "retained");
		m_wantToRestartCapture = true;
		OnCaptureDeviceSelected();
		break;
	}
	case ConfigurationApplyPolicy::Action::RestartRenderer:
		DebugLog::Log(
			"Configuration transaction accepted: identity=%s action=restart-renderer state=staged",
			m_stagedConfigurationIdentity.c_str());
		m_postRendererStartRequiresGraph = true;
		m_wantToRestartRenderer = true;
		UpdateState();
		break;
	case ConfigurationApplyPolicy::Action::ResetQueues:
	case ConfigurationApplyPolicy::Action::ApplyProfiles:
	case ConfigurationApplyPolicy::Action::ApplyState:
	{
		const bool replaceShortcuts = m_stagedShortcutsChanged;
		if (!PublishStagedConfiguration(replaceShortcuts)) return false;
		DebugLog::Log(
			"Configuration transaction accepted: action=%s state=published shortcuts=%s",
			ConfigurationApplyPolicy::ActionLabel(acceptedAction),
			replaceShortcuts ? "replaced" : "retained");
		break;
	}
	case ConfigurationApplyPolicy::Action::ApplyLogging:
		if (const auto* section = m_stagedConfiguration->GetSectionValues("logging"))
			m_configurationSnapshot["logging"] = *section;
		else
			m_configurationSnapshot.erase("logging");
		ClearStagedConfiguration();
		break;
	case ConfigurationApplyPolicy::Action::ReloadShortcuts:
		if (!PublishStagedShortcutsOnly()) return false;
		break;
	case ConfigurationApplyPolicy::Action::ApplyInterface:
		if (!PublishStagedConfiguration(false)) return false;
		DebugLog::Log(
			"Configuration transaction accepted: action=apply-display state=published");
		break;
	default:
		DebugLog::Log(
			"Configuration transaction complete: identity=%s action=save-only runtime=retained shortcuts=retained",
			m_stagedConfigurationIdentity.c_str());
		ClearStagedConfiguration();
		break;
	}
    if (loggingConfig) {
        CVideoProcessorApp::ApplyLoggingConfiguration(*loggingConfig);
        DebugLog::Log("Configuration logging applied live: enabled=%d enhanced=%d force_counter=%d",
            DebugLog::IsLoggingRequested(), DebugLog::IsEnhancedLoggingEnabled(), DebugLog::AlwaysShowCounter());
    }
    if (reloadCalibrationLut && m_videoRenderer &&
        acceptedAction != ConfigurationApplyPolicy::Action::RestartRenderer &&
        acceptedAction != ConfigurationApplyPolicy::Action::RestartCapture)
        m_videoRenderer->RequestCalibrationLutReload();
	return true;
}

void CVideoProcessorDlg::ConfigureActiveOutputSweep(
	bool enabled, DWORD holdMs, bool showInfo, bool captureRestart,
	const CString& suite, const CString& requestedTests)
{
	m_activeOutputSweepRequested = enabled;
	m_activeOutputSweepHoldMs = holdMs < 1000 ? 1000 :
		(holdMs > 600000 ? 600000 : holdMs);
	m_activeOutputSweepShowInfo = showInfo;
	m_activeOutputSweepCaptureRestart = captureRestart;
	m_activeOutputSweepSuite = suite;
	m_activeOutputSweepSuite.MakeLower();
	m_activeOutputSweepRequestedTests = requestedTests;
	if (!enabled)
		return;

	// A live output test is useful only on the actual fullscreen target. This
	// call occurs while command-line settings are applied, before capture starts.
	StartFullScreen(true);
	DebugLog::Log(
		"Active output sweep armed: suite=%S fullscreen=required hold_ms=%lu show_info=%d reinitialize=%s requested_tests=%S",
		m_activeOutputSweepSuite.GetString(),
		m_activeOutputSweepHoldMs, m_activeOutputSweepShowInfo ? 1 : 0,
		m_activeOutputSweepCaptureRestart ? "capture" : "renderer",
		m_activeOutputSweepRequestedTests.GetString());
}

bool CVideoProcessorDlg::StartActiveOutputSweep()
{
	if (!m_activeOutputSweepRequested || m_activeOutputSweepRunning)
		return false;
	if (!IsAlphaRendererSelected())
	{
		CompleteActiveOutputSweep(L"refused: VP Renderer is not selected");
		return false;
	}
	if (m_rendererFullscreenCheck.GetCheck() != BST_CHECKED)
	{
		CompleteActiveOutputSweep(L"refused: fullscreen target is not active");
		return false;
	}
	const bool hdrSuite = m_activeOutputSweepSuite.CompareNoCase(L"hdr") == 0;
	if (hdrSuite && (!m_captureDeviceVideoState || !m_captureDeviceVideoState->valid ||
		(m_captureDeviceVideoState->eotf != EOTF::PQ &&
			m_captureDeviceVideoState->eotf != EOTF::HLG &&
			m_captureDeviceVideoState->eotf != EOTF::HDR)))
	{
		CompleteActiveOutputSweep(
			L"refused: HDR suite requires live PQ, HLG, or HDR input");
		return false;
	}

	ConfigFile rendererConfig;
	if (!rendererConfig.Load(ConfigFile::RENDERER_FILENAME) ||
		rendererConfig.GetLoadedPath().empty())
	{
		CompleteActiveOutputSweep(L"refused: active renderer config was not found");
		return false;
	}
	const int wideLength = MultiByteToWideChar(CP_ACP, 0,
		rendererConfig.GetLoadedPath().c_str(), -1, nullptr, 0);
	if (wideLength <= 1)
	{
		CompleteActiveOutputSweep(L"refused: renderer config path is invalid");
		return false;
	}
	std::wstring configPath(static_cast<size_t>(wideLength), L'\0');
	MultiByteToWideChar(CP_ACP, 0, rendererConfig.GetLoadedPath().c_str(), -1,
		&configPath[0], wideLength);
	configPath.pop_back();
	std::wstring normalizedPath = configPath;
	std::transform(normalizedPath.begin(), normalizedPath.end(),
		normalizedPath.begin(), towlower);
	// The launch helper creates this isolated copy. Refusing every other path
	// guarantees the live runner cannot rewrite a normal user configuration.
	if (normalizedPath.find(L"active-output-sweep") == std::wstring::npos)
	{
		CompleteActiveOutputSweep(
			L"refused: launch with generated active-output-sweep config");
		DebugLog::Log(
			"Active output sweep refused: renderer_config=%s reason=not-isolated-sweep-copy",
			rendererConfig.GetLoadedPath().c_str());
		return false;
	}

	auto document = std::make_unique<ConfigEditorCore::ConfigDocument>();
	std::wstring error;
	if (!document->Load(configPath, error))
	{
		CString status;
		status.Format(L"refused: cannot load sweep config (%s)", error.c_str());
		CompleteActiveOutputSweep(status);
		return false;
	}
	m_activeOutputSweepDocument = std::move(document);
	m_activeOutputSweepOriginalDocument =
		std::make_unique<ConfigEditorCore::ConfigDocument>(*m_activeOutputSweepDocument);
	ClearActiveOutputSweepSummary("new-sweep");
	m_activeOutputSweepResults.clear();
	if (!hdrSuite)
	{
		m_activeOutputSweepCases = {
		{ L"1/10 legacy direct full/sRGB", "direct", "full", "srgb", false, false, false, false, false,
			L"Test 1/10: Baseline legacy presenter; expect Flip, Full range, sRGB pixels, and a successful Present" },
		{ L"2/10 VP direct full/sRGB", "direct", "full", "srgb", false, false, true, false, false,
			L"Test 2/10: VP-owned baseline; expect Flip, Full range, sRGB, verified DXGI application, and Present" },
		{ L"3/10 full/G22 guard off", "direct", "full", "2.2", false, false, false, false, false,
			L"Test 3/10: Full pure 2.2 guard off; expect an explicit safe fallback to Full/sRGB on the legacy presenter" },
		{ L"4/10 VP full/G22 proof", "direct", "full", "2.2", false, false, true, false, false,
			L"Test 4/10: VP-owned Full pure 2.2 proof; verify pixels/owner/DXGI/Present, then visually or meter-grade the curve" },
		{ L"5/10 limited/G22 guard off", "direct", "limited", "2.2", false, false, false, false, false,
			L"Test 5/10: Limited pure 2.2 guard off; expect an explicit safe fallback to Full/sRGB on the legacy presenter" },
		{ L"6/10 VP limited/G22 proof", "direct", "limited", "2.2", false, true, true, false, false,
			L"Test 6/10: VP-owned Limited pure 2.2 proof; verify pixels/owner/DXGI/Present, then meter-grade black floor and curve" },
		{ L"7/10 VP limited/G24", "direct", "limited", "2.4", false, false, true, false, false,
			L"Test 7/10: VP-owned Limited pure 2.4 control; verify contract, then compare black floor against tests 4 and 6" },
		{ L"8/10 VP full/sRGB 8-bit", "direct", "full", "srgb", true, false, true, false, false,
			L"Test 8/10: VP-owned 8-bit Full/sRGB control; compare banding and levels with the 10-bit baseline" },
		{ L"9/10 composed full/sRGB", "composed", "full", "srgb", false, false, false, false, false,
			L"Test 9/10: Composed Full/sRGB control; expect libplacebo bitblt presentation and a successful Present" },
		{ L"10/10 composed VP request", "composed", "full", "srgb", false, false, true, false, false,
			L"Test 10/10: Request VP ownership in Composed mode; expect documented libplacebo bitblt ownership, Full/sRGB, and Present" },
	};
	}
	else
	{
		// The HDR suite first brackets the target-nits boundary, then repeats the
		// non-redundant output contracts which can affect black floor or transfer.
		// Target primaries and HDMI BT.2020 signaling are selected by the launcher
		// and preserved across every case in this run.
		m_activeOutputSweepCases = {
			{ L"1/17 HDR 100 nits", "direct", "full", "2.2", false, false, true, false, false,
				L"HDR test 1/17: 100-nit target; VP-owned Full pure 2.2 anchor; meter-grade highlights, color, and black floor", "100", "auto", "auto", "auto", "auto" },
			{ L"2/17 HDR 200 nits", "direct", "full", "2.2", false, false, true, false, false,
				L"HDR test 2/17: 200-nit target; reported safe-boundary comparison on the same Full pure 2.2 contract", "200", "auto", "auto", "auto", "auto" },
			{ L"3/17 HDR 250 nits", "direct", "full", "2.2", false, false, true, false, false,
				L"HDR test 3/17: 250-nit target; first just-above-boundary color-crush check", "250", "auto", "auto", "auto", "auto" },
			{ L"4/17 HDR 300 nits", "direct", "full", "2.2", false, false, true, false, false,
				L"HDR test 4/17: 300-nit target; Full pure 2.2 baseline for mapping controls", "300", "auto", "auto", "auto", "auto" },
			{ L"5/17 HDR 400 nits", "direct", "full", "2.2", false, false, true, false, false,
				L"HDR test 5/17: 400-nit target; higher-target color and highlight stress comparison", "400", "auto", "auto", "auto", "auto" },
			{ L"6/17 HDR legacy full sRGB", "direct", "full", "srgb", false, false, false, false, false,
				L"HDR test 6/17: Legacy Full/sRGB baseline; compare curve and black floor with the VP-owned pure 2.2 anchor", "300" },
			{ L"7/17 HDR full G22 guard off", "direct", "full", "2.2", false, false, false, false, false,
				L"HDR test 7/17: Full pure 2.2 guard off; expect an explicit safe fallback to legacy Full/sRGB", "300" },
			{ L"8/17 HDR VP full G22", "direct", "full", "2.2", false, false, true, false, false,
				L"HDR test 8/17: VP-owned Full pure 2.2 proof; verify metadata/Present, then measure the physical curve", "300" },
			{ L"9/17 HDR limited G22 guard off", "direct", "limited", "2.2", false, false, false, false, false,
				L"HDR test 9/17: Limited pure 2.2 guard off; expect an explicit safe fallback to legacy Full/sRGB", "300" },
			{ L"10/17 HDR VP limited G22", "direct", "limited", "2.2", false, true, true, false, false,
				L"HDR test 10/17: VP-owned Limited pure 2.2 proof; meter-grade black floor against Full pure 2.2", "300" },
			{ L"11/17 HDR VP limited G24", "direct", "limited", "2.4", false, false, true, false, false,
				L"HDR test 11/17: VP-owned Limited pure 2.4 control; compare lifted blacks against Limited pure 2.2", "300" },
			{ L"12/17 HDR composed full sRGB", "composed", "full", "srgb", false, false, false, false, false,
				L"HDR test 12/17: Composed Full/sRGB control; expect libplacebo bitblt presentation and measure fullscreen/windowed behavior", "300" },
			{ L"13/17 HDR BT2390", "direct", "full", "2.2", false, false, true, false, false,
				L"HDR test 13/17: 300-nit Full pure 2.2; BT.2390 highlight roll-off", "300", "bt2390", "auto", "auto", "auto" },
			{ L"14/17 HDR Reinhard", "direct", "full", "2.2", false, false, true, false, false,
				L"HDR test 14/17: 300-nit Full pure 2.2; Reinhard compression comparison", "300", "reinhard", "auto", "auto", "auto" },
			{ L"15/17 HDR softclip", "direct", "full", "2.2", false, false, true, false, false,
				L"HDR test 15/17: 300-nit Full pure 2.2; soft-clip gamut-boundary comparison", "300", "auto", "softclip", "auto", "auto" },
			{ L"16/17 HDR peak off", "direct", "full", "2.2", false, false, true, false, false,
				L"HDR test 16/17: 300-nit Full pure 2.2; peak detection disabled", "300", "auto", "auto", "off", "auto" },
			{ L"17/17 HDR recovery 0", "direct", "full", "2.2", false, false, true, false, false,
				L"HDR test 17/17: 300-nit Full pure 2.2; contrast recovery disabled", "300", "auto", "auto", "auto", "0.0" },
		};
	}
	if (!m_activeOutputSweepRequestedTests.IsEmpty())
	{
		std::vector<bool> selected(m_activeOutputSweepCases.size(), false);
		const std::wstring expression = m_activeOutputSweepRequestedTests.GetString();
		auto parseNumber = [](const std::wstring& value, size_t& number)
		{
			if (value.empty())
				return false;
			wchar_t* end = nullptr;
			const unsigned long parsed = wcstoul(value.c_str(), &end, 10);
			if (end == value.c_str() || *end != L'\0' || parsed == 0)
				return false;
			number = static_cast<size_t>(parsed);
			return true;
		};
		bool valid = true;
		size_t start = 0;
		while (valid && start <= expression.size())
		{
			const size_t separator = expression.find(L',', start);
			std::wstring token = expression.substr(start,
				separator == std::wstring::npos ? std::wstring::npos : separator - start);
			const size_t firstCharacter = token.find_first_not_of(L" \t");
			const size_t lastCharacter = token.find_last_not_of(L" \t");
			if (firstCharacter == std::wstring::npos)
			{
				valid = false;
				break;
			}
			token = token.substr(firstCharacter, lastCharacter - firstCharacter + 1);
			const size_t dash = token.find(L'-');
			if (dash != std::wstring::npos && token.find(L'-', dash + 1) != std::wstring::npos)
			{
				valid = false;
				break;
			}
			size_t first = 0;
			size_t last = 0;
			if (dash == std::wstring::npos)
			{
				valid = parseNumber(token, first);
				last = first;
			}
			else
			{
				valid = parseNumber(token.substr(0, dash), first) &&
					parseNumber(token.substr(dash + 1), last) && first <= last;
			}
			if (!valid || last > selected.size())
			{
				valid = false;
				break;
			}
			for (size_t number = first; number <= last; ++number)
				selected[number - 1] = true;
			if (separator == std::wstring::npos)
				break;
			start = separator + 1;
		}
		if (!valid || std::find(selected.begin(), selected.end(), true) == selected.end())
		{
			CString error;
			error.Format(L"refused: invalid test list '%s' (use 2,5 or 2-5)",
				m_activeOutputSweepRequestedTests.GetString());
			CompleteActiveOutputSweep(error);
			return false;
		}
		std::vector<ActiveOutputSweepCase> filtered;
		for (size_t index = 0; index < selected.size(); ++index)
		{
			if (selected[index])
				filtered.push_back(m_activeOutputSweepCases[index]);
		}
		m_activeOutputSweepCases = std::move(filtered);
	}
	m_activeOutputSweepCaseIndex = 0;
	m_activeOutputSweepRunning = true;
	m_activeOutputSweepPaused = false;
	// The live test owns a separate native top-right banner. Do not force the
	// user's normal diagnostic panel on merely to identify the active contract.
	DebugLog::Log(
		"Active output sweep start: config=%S fullscreen_monitor=%S cases=%zu hold_ms=%lu",
		configPath.c_str(), m_fullscreenMonitorName.GetString(),
		m_activeOutputSweepCases.size(), m_activeOutputSweepHoldMs);
	return ApplyActiveOutputSweepCase(0);
}

bool CVideoProcessorDlg::ApplyActiveOutputSweepCase(size_t index)
{
	if (!m_activeOutputSweepDocument || index >= m_activeOutputSweepCases.size())
		return false;
	const ActiveOutputSweepCase& test = m_activeOutputSweepCases[index];
	auto& document = *m_activeOutputSweepDocument;
	const bool hdrSuite = m_activeOutputSweepSuite.CompareNoCase(L"hdr") == 0;
	auto applyTestSettings = [&document, &test, hdrSuite](const std::string& section)
	{
		document.SetKnown(section, "output_path_profile", "custom");
		document.SetKnown(section, "output_presentation", test.presentation);
		document.SetKnown(section, "output_range", test.range);
		document.SetKnown(section, "output_gamma", test.gamma);
		document.SetKnown(section, "diagnostic_force_8bit_sdr_swapchain",
			test.force8Bit ? "true" : "false");
		document.SetKnown(section, "diagnostic_allow_limited_g22",
			test.allowLimitedG22 ? "true" : "false");
		document.SetKnown(section, "diagnostic_allow_full_g22",
			"false");
		document.SetKnown(section, "diagnostic_vp_owned_dxgi_presenter",
			test.vpOwnedPresenter ? "true" : "false");
		document.SetKnown(section, "diagnostic_disable_compute",
			test.disableCompute ? "true" : "false");
		document.SetKnown(section, "diagnostic_disable_shader_cache",
			test.disableShaderCache ? "true" : "false");
		if (hdrSuite)
		{
			if (test.sdrTargetNits)
				document.SetKnown(section, "sdr_target_nits", test.sdrTargetNits);
			if (test.toneMapping)
				document.SetKnown(section, "tone_mapping", test.toneMapping);
			if (test.gamutMapping)
				document.SetKnown(section, "gamut_mapping", test.gamutMapping);
			if (test.peakDetection)
				document.SetKnown(section, "peak_detection", test.peakDetection);
			if (test.contrastRecovery)
				document.SetKnown(section, "contrast_recovery", test.contrastRecovery);
			if (test.targetPrimaries)
				document.SetKnown(section, "target_primaries", test.targetPrimaries);
			if (test.reportBt2020ToDisplay)
				document.SetKnown(section, "report_bt2020_to_display",
					test.reportBt2020ToDisplay);
		}
		document.SetKnown(section, "output_diagnostics", "true");
	};
	for (const std::string& section : document.SectionNames())
	{
		const std::string normalized = ConfigFile::NormalizeName(section);
		if (normalized != "vprenderer" &&
			!(normalized.rfind("vprenderer.", 0) == 0 &&
				normalized.substr(strlen("vprenderer.")).find('.') == std::string::npos))
		{
			continue;
		}
		applyTestSettings(section);
	}
	// Ensure there is a base display section even for a minimal profile file.
	applyTestSettings("vprenderer");

	ConfigEditorCore::SaveResult saveResult;
	std::wstring error;
	if (!ConfigEditorCore::SaveSafely(document, saveResult, error))
	{
		CString status;
		status.Format(L"sweep save failed: %s", error.c_str());
		DebugLog::Log("Active output sweep failed: case=%zu detail=%S", index + 1,
			error.c_str());
		RestoreActiveOutputSweepConfiguration(status);
		return false;
	}
	m_activeOutputSweepCaseIndex = index;
	m_activeOutputSweepAwaitingLiveFrame = true;
	m_activeOutputSweepCaseFailed = false;
	m_activeOutputSweepBannerState = SweepBannerState::Testing;
	m_activeOutputSweepCaseResult = SweepResultState::Failed;
	m_activeOutputSweepCaseDetail.Empty();
	m_activeOutputSweepDeadlineTick = GetTickCount64() + 15000;
	if (hdrSuite)
	{
		const std::string targetPrimaries = document.Get("vprenderer",
			"target_primaries");
		const std::string reportBt2020 = document.Get("vprenderer",
			"report_bt2020_to_display");
		m_activeOutputSweepStatus.Format(
			L"%s\nTarget primaries: %S; BT.2020 InfoFrame: %S\nRestarting %s for this test",
			test.description, targetPrimaries.c_str(), reportBt2020.c_str(),
			m_activeOutputSweepCaptureRestart ? L"capture" : L"renderer");
	}
	else
	{
		m_activeOutputSweepStatus.Format(L"%s\nRestarting %s for this test",
			test.description,
			m_activeOutputSweepCaptureRestart ? L"capture" : L"renderer");
	}
	DebugLog::Log(
		"Active output sweep case: suite=%S index=%zu label=%S presentation=%s range=%s gamma=%s target_nits=%s tone_mapping=%s gamut_mapping=%s peak_detection=%s contrast_recovery=%s target_primaries=%s report_bt2020=%s force8=%d allow_full_g22=%d vp_owned=%d no_compute=%d no_shader_cache=%d action=%s-restart backup=%S",
		m_activeOutputSweepSuite.GetString(),
		index + 1, test.label, test.presentation, test.range, test.gamma,
		test.sdrTargetNits ? test.sdrTargetNits : "(unchanged)",
		test.toneMapping ? test.toneMapping : "(unchanged)",
		test.gamutMapping ? test.gamutMapping : "(unchanged)",
		test.peakDetection ? test.peakDetection : "(unchanged)",
		test.contrastRecovery ? test.contrastRecovery : "(unchanged)",
		test.targetPrimaries ? test.targetPrimaries : "(unchanged)",
		test.reportBt2020ToDisplay ? test.reportBt2020ToDisplay : "(unchanged)",
		test.force8Bit ? 1 : 0,
		(test.vpOwnedPresenter && strcmp(test.range, "full") == 0 &&
			strcmp(test.gamma, "2.2") == 0) ? 1 : 0,
		test.vpOwnedPresenter ? 1 : 0,
		test.disableCompute ? 1 : 0, test.disableShaderCache ? 1 : 0,
		m_activeOutputSweepCaptureRestart ? "capture" : "renderer",
		saveResult.backupPath.c_str());
	if (!ApplyActiveOutputSweepConfiguration())
	{
		RestoreActiveOutputSweepConfiguration(L"configuration application failed");
		return false;
	}
	UpdateStatsOverlay();
	return true;
}

bool CVideoProcessorDlg::ApplyActiveOutputSweepConfiguration()
{
	if (m_activeOutputSweepCaptureRestart)
	{
		ApplySavedConfiguration();
		return true;
	}
	if (!StageSavedConfiguration("active-output-sweep-renderer-restart", true))
	{
		DebugLog::Log("Active output sweep failed: renderer-only configuration stage rejected");
		return false;
	}
	// These options are constructed into the D3D11 device and swapchain. A
	// renderer rebuild is still necessary, but capture remains live. This is the
	// closest valid no-full-teardown experiment until the renderer exposes a
	// transactional live output-contract API.
	if (m_stagedConfigurationAction == ConfigurationApplyPolicy::Action::RestartCapture)
	{
		DebugLog::Log("Active output sweep override: policy=restart-capture action=restart-renderer reason=renderer-only experiment");
		m_stagedConfigurationAction = ConfigurationApplyPolicy::Action::RestartRenderer;
	}
	if (m_stagedConfigurationAction != ConfigurationApplyPolicy::Action::RestartRenderer)
	{
		DebugLog::Log("Active output sweep failed: renderer-only action=%s is not restart-renderer",
			ConfigurationApplyPolicy::ActionLabel(m_stagedConfigurationAction));
		return false;
	}
	m_postRendererStartRequiresGraph = true;
	m_wantToRestartRenderer = true;
	UpdateState();
	return true;
}

void CVideoProcessorDlg::RestoreActiveOutputSweepConfiguration(const wchar_t* reason)
{
	if (!m_activeOutputSweepDocument || !m_activeOutputSweepOriginalDocument)
	{
		CompleteActiveOutputSweep(reason);
		return;
	}
	auto restore = std::make_unique<ConfigEditorCore::ConfigDocument>(
		*m_activeOutputSweepDocument);
	// Preserve the current loaded bytes for SafeSave's external-edit guard, but
	// restore the original document byte-for-byte (including comments/order).
	restore->lines = m_activeOutputSweepOriginalDocument->lines;
	restore->lineEnding = m_activeOutputSweepOriginalDocument->lineEnding;
	restore->hasTerminalLineEnding =
		m_activeOutputSweepOriginalDocument->hasTerminalLineEnding;
	ConfigEditorCore::SaveResult saveResult;
	std::wstring error;
	if (!ConfigEditorCore::SaveSafely(*restore, saveResult, error))
	{
		m_activeOutputSweepStatus.Format(
			L"restore failed - test config retained (%s)", error.c_str());
		DebugLog::Log("Active output sweep restore failed: detail=%S", error.c_str());
		CompleteActiveOutputSweep(m_activeOutputSweepStatus);
		return;
	}
	m_activeOutputSweepDocument = std::move(restore);
	m_activeOutputSweepRestorePending = true;
	m_activeOutputSweepAwaitingLiveFrame = false;
	m_activeOutputSweepCaseFailed = false;
	m_activeOutputSweepStatus.Format(L"%s - restoring test config", reason);
	DebugLog::Log("Active output sweep restore: result=%S backup=%S action=%s-restart",
		reason, saveResult.backupPath.c_str(),
		m_activeOutputSweepCaptureRestart ? "capture" : "renderer");
	if (!ApplyActiveOutputSweepConfiguration())
	{
		CompleteActiveOutputSweep(L"restore saved but renderer restart failed");
		return;
	}
	UpdateStatsOverlay();
}

void CVideoProcessorDlg::CompleteActiveOutputSweep(const wchar_t* result)
{
	m_activeOutputSweepRequested = false;
	m_activeOutputSweepRunning = false;
	m_activeOutputSweepAwaitingLiveFrame = false;
	m_activeOutputSweepPaused = false;
	m_activeOutputSweepCaseFailed = false;
	m_activeOutputSweepRestorePending = false;
	m_activeOutputSweepStatus = result;
	m_activeOutputSweepSummaryVisible = !m_activeOutputSweepResults.empty();
	m_activeOutputSweepSummaryStartedTick = m_activeOutputSweepSummaryVisible ?
		GetTickCount64() : 0;
	DebugLog::Log("Active output sweep complete: result=%S", result);
	if (m_activeOutputSweepSummaryVisible)
	{
		const size_t failed = static_cast<size_t>(std::count_if(
			m_activeOutputSweepResults.begin(), m_activeOutputSweepResults.end(),
			[](const SweepSummaryItem& item)
			{
				return item.state == SweepResultState::Failed;
			}));
		DebugLog::Log("Active output sweep summary retained: successful=%zu failed=%zu clear_on=renderer-reset-or-rebuild",
			m_activeOutputSweepResults.size() - failed, failed);
		UpdateStatsOverlay();
	}
	else if (m_videoRenderer)
		m_videoRenderer->SetNativeSweepOverlay(nullptr, 0, 0, 0, 0);
}

void CVideoProcessorDlg::RecordActiveOutputSweepResult(SweepResultState state,
	const wchar_t* detail)
{
	if (m_activeOutputSweepCaseIndex >= m_activeOutputSweepCases.size() ||
		m_activeOutputSweepResults.size() > m_activeOutputSweepCaseIndex)
		return;
	SweepSummaryItem item;
	item.label = m_activeOutputSweepCases[m_activeOutputSweepCaseIndex].description;
	item.detail = detail;
	item.state = state;
	m_activeOutputSweepResults.push_back(std::move(item));
}

bool CVideoProcessorDlg::EvaluateActiveOutputSweepCase(
	SweepResultState& state, CString& detail) const
{
	using namespace ActiveOutputSweepPolicy;
	using namespace RendererOutputContract;
	state = SweepResultState::Failed;
	detail.Empty();
	if (!m_videoRenderer ||
		m_activeOutputSweepCaseIndex >= m_activeOutputSweepCases.size())
	{
		detail = L"renderer or active test case is unavailable";
		return false;
	}

	const ActiveOutputSweepCase& test =
		m_activeOutputSweepCases[m_activeOutputSweepCaseIndex];
	Status actual;
	if (!m_videoRenderer->GetOutputContractStatus(actual))
	{
		detail = L"renderer did not expose structured output-contract state";
		return false;
	}

	Expected expected;
	const bool direct = strcmp(test.presentation, "direct") == 0;
	const bool composed = strcmp(test.presentation, "composed") == 0;
	const bool limited = strcmp(test.range, "limited") == 0;
	const bool gamma22 = strcmp(test.gamma, "2.2") == 0;
	const bool gamma24 = strcmp(test.gamma, "2.4") == 0;
	const bool limitedGammaSupported = strcmp(test.gamma, "auto") == 0 ||
		gamma24 || (gamma22 && test.allowLimitedG22);
	const bool expectedFallback = limited && !limitedGammaSupported;
	expected.disposition = expectedFallback ? Disposition::FALLBACK :
		Disposition::EXACT;
	expected.presentation = composed ? Presentation::BITBLT :
		direct ? Presentation::FLIP : Presentation::UNKNOWN;
	expected.range = expectedFallback ? Range::FULL :
		limited ? Range::LIMITED : Range::FULL;
	const auto configuredTransfer = [gamma = std::string(test.gamma)]()
	{
		if (gamma == "bt1886") return Transfer::BT1886;
		if (gamma == "1.8") return Transfer::GAMMA18;
		if (gamma == "2.0") return Transfer::GAMMA20;
		if (gamma == "2.2") return Transfer::GAMMA22;
		if (gamma == "2.4") return Transfer::GAMMA24;
		if (gamma == "2.6") return Transfer::GAMMA26;
		if (gamma == "2.8") return Transfer::GAMMA28;
		return Transfer::SRGB;
	};
	expected.transfer = expectedFallback ? Transfer::SRGB :
		(limited && strcmp(test.gamma, "auto") == 0) ?
		Transfer::GAMMA24 : configuredTransfer();
	expected.requireVpOwner = test.vpOwnedPresenter && direct;
	expected.requireDxgiVerification = expected.requireVpOwner;
	expected.swapchainBitDepth = expected.requireVpOwner ?
		(test.force8Bit ? 8u : 10u) : 0u;
	const std::string configuredPrimaries = m_activeOutputSweepDocument ?
		m_activeOutputSweepDocument->Get("vprenderer", "target_primaries") :
		std::string();
	const std::string normalizedPrimaries =
		ConfigFile::NormalizeName(configuredPrimaries);
	expected.primaries = normalizedPrimaries == "bt2020" ? Primaries::BT2020 :
		normalizedPrimaries == "p3_d65" ? Primaries::P3_D65 : Primaries::REC709;
	const bool hdrSuite = m_activeOutputSweepSuite.CompareNoCase(L"hdr") == 0;
	expected.measurementRequired = !expectedFallback &&
		(hdrSuite || strcmp(test.gamma, "auto") != 0 || limited || test.force8Bit);

	const Decision decision = Evaluate(expected, actual);
	state = decision.verdict == Verdict::PASS ? SweepResultState::Passed :
		decision.verdict == Verdict::EXPECTED ? SweepResultState::Expected :
		decision.verdict == Verdict::MEASURE ? SweepResultState::Measure :
		SweepResultState::Failed;
	const wchar_t* range = actual.range == Range::FULL ? L"Full" :
		actual.range == Range::LIMITED ? L"Limited" : L"Unknown";
	const wchar_t* transfer = actual.transfer == Transfer::BT1886 ? L"BT.1886" :
		actual.transfer == Transfer::GAMMA18 ? L"Pure1.8" :
		actual.transfer == Transfer::GAMMA20 ? L"Pure2.0" :
		actual.transfer == Transfer::GAMMA22 ? L"Pure2.2" :
		actual.transfer == Transfer::GAMMA24 ? L"Pure2.4" :
		actual.transfer == Transfer::GAMMA26 ? L"Pure2.6" :
		actual.transfer == Transfer::GAMMA28 ? L"Pure2.8" :
		actual.transfer == Transfer::SRGB ? L"sRGB" : L"Unknown";
	const wchar_t* owner = actual.vpOwnsPresentation ? L"VP" : L"libplacebo";
	const wchar_t* primaries = actual.primaries == Primaries::BT2020 ?
		L"BT.2020" : actual.primaries == Primaries::P3_D65 ? L"P3-D65" :
		actual.primaries == Primaries::REC709 ? L"Rec.709" : L"Unknown";
	const wchar_t* content = actual.rendererContent ==
		RendererContentEvidence::NONBLACK ? L"nonblack" :
		actual.rendererContent == RendererContentEvidence::ALL_BLACK ? L"black" :
		L"unverified";
	const wchar_t* delivery = actual.displayDelivery ==
		DisplayDeliveryEvidence::PRESENTED ? L"presented" :
		actual.displayDelivery == DisplayDeliveryEvidence::SUBMITTED ? L"submitted-only" :
		L"unverified";
	detail.Format(L"%S; actual=%s/%s/%s/%ubit owner=%s accepted=%d verified=%d submissions=%llu rendered=%s display_delivery=%s format=%S DXGI=%S",
		decision.reason.c_str(), range, transfer, primaries,
		actual.swapchainBitDepth, owner,
		actual.requestedContractActive ? 1 : 0,
		actual.dxgiAppliedVerified ? 1 : 0,
		static_cast<unsigned long long>(actual.successfulPresents), content, delivery,
		actual.swapchainFormat.empty() ? "(none)" :
			actual.swapchainFormat.c_str(),
		actual.dxgiDeclaration.empty() ? "(none)" :
			actual.dxgiDeclaration.c_str());
	return decision.verdict != Verdict::WAITING;
}

bool CVideoProcessorDlg::TryClassifyActiveOutputSweepCase(
	ULONGLONG now, const char* trigger)
{
	if (!m_activeOutputSweepRunning || !m_activeOutputSweepAwaitingLiveFrame ||
		m_activeOutputSweepCaseIndex >= m_activeOutputSweepCases.size())
	{
		return false;
	}

	SweepResultState state = SweepResultState::Failed;
	CString detail;
	if (!EvaluateActiveOutputSweepCase(state, detail))
		return false;

	m_activeOutputSweepAwaitingLiveFrame = false;
	m_activeOutputSweepCaseResult = state;
	m_activeOutputSweepCaseDetail = detail;
	m_activeOutputSweepCaseFailed = state == SweepResultState::Failed;
	m_activeOutputSweepBannerState = state == SweepResultState::Passed ?
		SweepBannerState::Passed : state == SweepResultState::Expected ?
		SweepBannerState::Expected : state == SweepResultState::Measure ?
		SweepBannerState::Measure : SweepBannerState::Failed;
	m_activeOutputSweepDeadlineTick = now +
		(m_activeOutputSweepCaseFailed ?
			(std::min<DWORD>)(m_activeOutputSweepHoldMs, 5000) :
			m_activeOutputSweepHoldMs);
	const wchar_t* label = state == SweepResultState::Passed ? L"PASS" :
		state == SweepResultState::Expected ? L"EXPECTED" :
		state == SweepResultState::Measure ? L"MEASURE" : L"FAIL";
	m_activeOutputSweepStatus.Format(L"%s\n%s: %s; holding %lus",
		m_activeOutputSweepCases[m_activeOutputSweepCaseIndex].description,
		label, detail.GetString(),
		(m_activeOutputSweepDeadlineTick - now) / 1000);
	DebugLog::Log(
		"Active output sweep live classification: index=%zu state=%d trigger=%s hold_ms=%llu detail=%S",
		m_activeOutputSweepCaseIndex + 1, static_cast<int>(state), trigger,
		m_activeOutputSweepDeadlineTick - now, detail.GetString());
	UpdateStatsOverlay();
	return true;
}

void CVideoProcessorDlg::ToggleActiveOutputSweepPause()
{
	if (!m_activeOutputSweepRunning || m_activeOutputSweepRestorePending)
		return;

	const ULONGLONG now = GetTickCount64();
	m_activeOutputSweepPaused = !m_activeOutputSweepPaused;
	if (m_activeOutputSweepPaused)
	{
		if (m_videoRenderer)
			m_videoRenderer->SetNativeSweepOverlay(nullptr, 0, 0, 0, 0);
		DebugLog::Log(
			"Active output sweep measurement pause: index=%zu paused=1 overlay=hidden",
			m_activeOutputSweepCaseIndex + 1);
		return;
	}

	// Resuming is an intentional fresh observation interval. If output is
	// still settling, restart the bounded initialization wait; otherwise give
	// the tester the complete configured hold time again.
	m_activeOutputSweepDeadlineTick = now +
		(m_activeOutputSweepAwaitingLiveFrame ? 15000 :
			m_activeOutputSweepHoldMs);
	DebugLog::Log(
		"Active output sweep measurement pause: index=%zu paused=0 overlay=restored countdown_restarted_ms=%llu awaiting_evidence=%d",
		m_activeOutputSweepCaseIndex + 1,
		m_activeOutputSweepDeadlineTick - now,
		m_activeOutputSweepAwaitingLiveFrame ? 1 : 0);
	UpdateStatsOverlay();
}

void CVideoProcessorDlg::ClearActiveOutputSweepSummary(const char* reason)
{
	if (!m_activeOutputSweepSummaryVisible)
		return;
	m_activeOutputSweepSummaryVisible = false;
	m_activeOutputSweepSummaryStartedTick = 0;
	m_activeOutputSweepResults.clear();
	DebugLog::Log("Active output sweep summary cleared: reason=%s", reason);
	if (m_videoRenderer)
		m_videoRenderer->SetNativeSweepOverlay(nullptr, 0, 0, 0, 0);
}

void CVideoProcessorDlg::UpdateActiveOutputSweep(ULONGLONG now)
{
	if (m_activeOutputSweepRequested && !m_activeOutputSweepRunning)
	{
		if (m_rendererState == RendererState::RENDERSTATE_RENDERING &&
			m_videoRenderer)
			StartActiveOutputSweep();
		return;
	}
	if (!m_activeOutputSweepRunning)
		return;
	if (m_activeOutputSweepRestorePending)
	{
		if (m_rendererState == RendererState::RENDERSTATE_RENDERING &&
			m_videoRenderer)
			CompleteActiveOutputSweep(L"complete - original test config restored");
		return;
	}
	if (m_activeOutputSweepPaused)
		return;
	// The first live-frame message normally arrives before DXGI frame
	// statistics have recovered from the expected post-recreate DISJOINT
	// state. Keep polling the structured contract during the settle window so
	// later presented-frame evidence can classify the case.
	if (TryClassifyActiveOutputSweepCase(now, "settle-poll"))
		return;
	if (now < m_activeOutputSweepDeadlineTick)
		return;
	if (m_activeOutputSweepAwaitingLiveFrame)
	{
		DebugLog::Log("Active output sweep case timed out: index=%zu reason=no-live-frame timeout_ms=15000",
			m_activeOutputSweepCaseIndex + 1);
		m_activeOutputSweepAwaitingLiveFrame = false;
		m_activeOutputSweepCaseFailed = true;
		m_activeOutputSweepBannerState = SweepBannerState::Failed;
		m_activeOutputSweepCaseResult = SweepResultState::Failed;
		SweepResultState classifiedState = SweepResultState::Failed;
		CString classifiedDetail;
		if (EvaluateActiveOutputSweepCase(classifiedState, classifiedDetail))
			m_activeOutputSweepCaseDetail = classifiedDetail;
		else
			m_activeOutputSweepCaseDetail = L"no live frame after 15 seconds";
		const ULONGLONG failureHoldMs = m_activeOutputSweepHoldMs < 5000 ?
			m_activeOutputSweepHoldMs : 5000;
		m_activeOutputSweepDeadlineTick = now + failureHoldMs;
		m_activeOutputSweepStatus.Format(L"%s\nFAIL: %s; holding failure",
			m_activeOutputSweepCases[m_activeOutputSweepCaseIndex].description,
			m_activeOutputSweepCaseDetail.GetString());
		DebugLog::Log("Active output sweep case failure hold: index=%zu hold_ms=%llu",
			m_activeOutputSweepCaseIndex + 1,
			m_activeOutputSweepDeadlineTick - now);
		UpdateStatsOverlay();
		return;
	}
	if (m_activeOutputSweepCaseFailed)
	{
		RecordActiveOutputSweepResult(SweepResultState::Failed,
			m_activeOutputSweepCaseDetail.GetString());
		DebugLog::Log("Active output sweep case failed after visible hold: index=%zu",
			m_activeOutputSweepCaseIndex + 1);
	}
	else
	{
		SweepResultState state = SweepResultState::Failed;
		CString detail;
		if (!EvaluateActiveOutputSweepCase(state, detail))
		{
			state = SweepResultState::Failed;
			detail = L"output metadata did not settle before the hold completed";
		}
		RecordActiveOutputSweepResult(state, detail.GetString());
		const char* verdict = state == SweepResultState::Passed ? "PASS" :
			state == SweepResultState::Expected ? "EXPECTED" :
			state == SweepResultState::Measure ? "MEASURE" : "FAIL";
		DebugLog::Log("Active output sweep assertion: index=%zu verdict=%s hold_ms=%lu detail=%S",
			m_activeOutputSweepCaseIndex + 1, verdict,
			m_activeOutputSweepHoldMs, detail.GetString());
	}
	const size_t next = m_activeOutputSweepCaseIndex + 1;
	if (next < m_activeOutputSweepCases.size())
		ApplyActiveOutputSweepCase(next);
	else
		RestoreActiveOutputSweepConfiguration(L"all cases complete");
}

bool CVideoProcessorDlg::StageSavedConfiguration(
	const char* reason, bool stageAccelerators,
	const std::string& candidatePath, const std::string& logicalPath)
{
	ClearStagedConfiguration();
	const auto readPolicy = strcmp(reason, "renderer-lifecycle") == 0 ?
		ConfigFile::ReadPolicy::ReuseUnchanged : ConfigFile::ReadPolicy::Fresh;
	std::unique_ptr<ConfigFile> candidate;
	ConfigurationSnapshot candidateSnapshot;
	for (unsigned int attempt = 1; attempt <= 3; ++attempt)
	{
		auto first = std::make_unique<ConfigFile>();
		const bool firstLoaded = candidatePath.empty() ?
			first->Load(ConfigFile::DEFAULT_FILENAME, readPolicy) :
			first->LoadStagedCandidate(candidatePath, logicalPath, readPolicy);
		if (!firstLoaded)
		{
			DebugLog::Log(
				"Configuration reload rejected: reason=%s attempt=%u failure=load",
				reason, attempt);
			continue;
		}
		const ConfigurationSnapshot firstSnapshot =
			CaptureConfigurationSnapshot(*first);
		auto second = std::make_unique<ConfigFile>();
		const bool secondLoaded = candidatePath.empty() ?
			second->Load(ConfigFile::DEFAULT_FILENAME, readPolicy) :
			second->LoadStagedCandidate(candidatePath, logicalPath, readPolicy);
		if (!secondLoaded ||
			CaptureConfigurationSnapshot(*second) != firstSnapshot)
		{
			DebugLog::Log(
				"Configuration reload retry: reason=%s attempt=%u failure=unstable-file",
				reason, attempt);
			continue;
		}
		candidateSnapshot = firstSnapshot;
		candidate = std::move(second);
		break;
	}
	if (!candidate)
	{
		DebugLog::Log(
			"Configuration reload retained last-known-good: reason=%s failure=stable-snapshot-unavailable",
			reason);
		return false;
	}

	std::string error;
	if (!MainConfigSchema::Validate(*candidate, error))
	{
		DebugLog::Log(
			"Configuration reload retained last-known-good: reason=%s failure=validation detail=%s",
			reason, error.c_str());
		return false;
	}
	if (!StageRuntimeSettings(*candidate, error))
	{
		DebugLog::Log(
			"Configuration reload retained last-known-good: reason=%s failure=runtime-settings detail=%s",
			reason, error.c_str());
		return false;
	}
	// Resolve against current source facts in an isolated runtime. This proves
	// profile discovery and rule resolution before the live runtime is touched.
	UnifiedProfileRuntime::Runtime candidateRuntime;
	if (!candidateRuntime.Initialize(*candidate,
		GetUnifiedProfileSourceLookup(), error))
	{
		DebugLog::Log(
			"Configuration reload retained last-known-good: reason=%s failure=profile-resolution detail=%s",
			reason, error.c_str());
		return false;
	}

	const std::vector<std::string> changed =
		ChangedConfigurationSections(m_configurationSnapshot, candidateSnapshot);
	const std::vector<ConfigurationApplyPolicy::Change> changedValues =
		ChangedConfigurationValues(m_configurationSnapshot, candidateSnapshot);
	m_stagedEditorApply = strcmp(reason, "editor-apply") == 0;
	m_stagedRendererChanged = std::any_of(changedValues.begin(),
		changedValues.end(), [](const ConfigurationApplyPolicy::Change& change)
		{
			const std::string section = ConfigFile::NormalizeName(change.section);
			return (section == "general" || section == "command_line") &&
				ConfigFile::NormalizeName(change.key) == "renderer";
		});
	const bool directShowActive = m_videoRenderer &&
		m_activeRendererIsDirectShow;
	m_stagedConfigurationAction =
		ConfigurationApplyPolicy::ClassifyChanges(changedValues,
			directShowActive);
	const bool fullscreenMonitorSelectionChanged = std::any_of(
		changedValues.begin(), changedValues.end(),
		ConfigurationApplyPolicy::IsFullscreenMonitorSelectionChange);
	if (fullscreenMonitorSelectionChanged)
	{
		m_stagedRuntimeSettings.hasFullscreenMonitorName = true;
		std::string fullscreenMonitorName;
		if (candidate->TryGetString("general", "fullscreen_monitor_name",
			fullscreenMonitorName) ||
			candidate->TryGetString("command_line", "fullscreen_monitor_name",
				fullscreenMonitorName))
		{
			m_stagedRuntimeSettings.fullscreenMonitorName =
				fullscreenMonitorName.c_str();
		}
	}
	m_stagedLoggingChanged = std::any_of(changedValues.begin(), changedValues.end(),
		[](const ConfigurationApplyPolicy::Change& change) {
			return ConfigurationApplyPolicy::ClassifyChange(change) == ConfigurationApplyPolicy::Action::ApplyLogging;
		});
	m_stagedShortcutsChanged = std::any_of(changedValues.begin(),
		changedValues.end(), ConfigurationApplyPolicy::IsShortcutAffectingChange);
	stageAccelerators = stageAccelerators ||
		ConfigurationLiveApply::ShouldStageShortcutTable(
			m_stagedShortcutsChanged,
			m_stagedConfigurationAction ==
				ConfigurationApplyPolicy::Action::RestartRenderer);
	if (stageAccelerators)
	{
		ConfigFile rendererConfig;
		const ConfigFile* rendererConfigPtr = nullptr;
		for (unsigned int attempt = 1; attempt <= 3; ++attempt)
		{
			ConfigFile firstRendererConfig;
			if (!firstRendererConfig.Load(ConfigFile::RENDERER_FILENAME, readPolicy))
				break; // Optional Alpha renderer override is absent.
			ConfigFile secondRendererConfig;
			if (secondRendererConfig.Load(ConfigFile::RENDERER_FILENAME, readPolicy) &&
				CaptureConfigurationSnapshot(firstRendererConfig) ==
					CaptureConfigurationSnapshot(secondRendererConfig))
			{
				rendererConfig = std::move(secondRendererConfig);
				rendererConfigPtr = &rendererConfig;
				break;
			}
			if (attempt == 3)
			{
				DebugLog::Log(
					"Configuration reload retained last-known-good: reason=%s failure=unstable-renderer-config",
					reason);
				ClearStagedConfiguration();
				return false;
			}
		}
		if (rendererConfigPtr)
		{
			RendererProfileConfig::Model rendererModel;
			if (!DisplayRuleExpression::ValidateConfig(*rendererConfigPtr,
				error) ||
				!RendererProfileConfig::Read(*rendererConfigPtr,
					rendererModel, error))
			{
				DebugLog::Log(
					"Configuration reload retained last-known-good: reason=%s failure=renderer-config-validation detail=%s",
					reason, error.c_str());
				ClearStagedConfiguration();
				return false;
			}
		}
		m_stagedAccelerator = CreateConfiguredAccelerators(
			m_stagedShaderShortcutRules, m_stagedShaderShortcutKeys,
			m_stagedDisplayRuleShortcutRules,
			m_stagedRendererShortcutIndices,
			m_stagedUnifiedProfileShortcutKeys,
			m_stagedConfiguredAccelerators, candidate.get(),
			rendererConfigPtr, true, &error);
		if (!m_stagedAccelerator)
		{
			DebugLog::Log(
				"Configuration reload retained last-known-good: reason=%s failure=accelerator-build detail=%s",
				reason, error.empty() ? "CreateAcceleratorTable failed" :
					error.c_str());
			ClearStagedConfiguration();
			return false;
		}
	}

	uint64_t fingerprint = 1469598103934665603ull;
	for (const auto& section : candidateSnapshot)
	{
		for (const unsigned char value : section.first)
			fingerprint = (fingerprint ^ value) * 1099511628211ull;
		for (const auto& setting : section.second)
		{
			for (const unsigned char value : setting.first)
				fingerprint = (fingerprint ^ value) * 1099511628211ull;
			for (const unsigned char value : setting.second)
				fingerprint = (fingerprint ^ value) * 1099511628211ull;
		}
	}
	std::ostringstream identity;
	identity << candidate->GetLoadedPath() << "#" << std::hex << fingerprint;
	m_stagedConfigurationIdentity = identity.str();
	m_stagedConfiguration = std::move(candidate);
	DebugLog::Log(
		"Configuration reload staged: reason=%s identity=%s action=%s categories=%s directshow_active=%d shortcuts=%s shortcut_changes=%d editor_apply=%d renderer_changed=%d session_renderer=%S accepted_renderer=%S",
		reason, m_stagedConfigurationIdentity.c_str(),
		ConfigurationApplyPolicy::ActionLabel(m_stagedConfigurationAction),
		changed.empty() ? "(none)" : JoinConfigurationSections(changed).c_str(),
		directShowActive ? 1 : 0,
		m_stagedAccelerator ? "staged" : "retained",
		m_stagedShortcutsChanged ? 1 : 0,
		m_stagedEditorApply ? 1 : 0,
		m_stagedRendererChanged ? 1 : 0,
		m_sessionRendererOverride.IsEmpty() ? L"(none)" :
			m_sessionRendererOverride.GetString(),
		m_acceptedRendererName.IsEmpty() ? L"(none)" :
			m_acceptedRendererName.GetString());
	return true;
}

bool CVideoProcessorDlg::StageRuntimeSettings(
	const ConfigFile& config, std::string& error)
{
	m_stagedRuntimeSettings = StagedRuntimeSettings();
	// Removing a previously configured override restores its default. If neither
	// snapshot specifies it, preserve command-line/session defaults.
	const auto previousInputSnapshot = m_profileRuntime.GetSnapshot();
	const auto wasConfigured = [&previousInputSnapshot](bool vpRenderer, const char* key)
	{
		std::string ignored;
		return previousInputSnapshot && previousInputSnapshot->configuration &&
			BackendInputConfig::TryGet(*previousInputSnapshot->configuration, vpRenderer, key, ignored);
	};
	m_stagedRuntimeSettings.hasDirectShowVideoConversion = wasConfigured(false, "video_conversion");
	m_stagedRuntimeSettings.hasVpRendererVideoConversion = wasConfigured(true, "video_conversion");
	m_stagedRuntimeSettings.hasDirectShowContainerColorSpace = wasConfigured(false, "container_colorspace");
	m_stagedRuntimeSettings.hasVpRendererContainerColorSpace = wasConfigured(true, "container_colorspace");
	m_stagedRuntimeSettings.hasDirectShowHdrColorSpace = wasConfigured(false, "hdr_colorspace");
	m_stagedRuntimeSettings.hasVpRendererHdrColorSpace = wasConfigured(true, "hdr_colorspace");
	m_stagedRuntimeSettings.hasDirectShowHdrLuminance = wasConfigured(false, "hdr_luminance");
	m_stagedRuntimeSettings.hasVpRendererHdrLuminance = wasConfigured(true, "hdr_luminance");

	auto getApplicationValue = [&config](const char* key,
		std::string& value)
	{
		return config.TryGetString("general", key, value) ||
			config.TryGetString("command_line", key, value);
	};
	auto getDirectShowValue = [&config, &getApplicationValue](const char* key,
		std::string& value)
	{
		return config.TryGetString("directshow", key, value) ||
			getApplicationValue(key, value);
	};
	auto getBackendInputValue = [&config](bool vpRenderer,
		const char* key, std::string& value)
	{
		return BackendInputConfig::TryGet(config, vpRenderer, key, value);
	};
	auto invalid = [&error](const char* key, const std::string& value)
	{
		error = std::string("unsupported value for ") + key + ": " + value;
		return false;
	};
	std::string value;
	if (!ReadProfileChangeDisplaySeconds(config,
		m_stagedRuntimeSettings.profileChangeDisplaySeconds, error))
		return false;
	if (!ReadShortcutsForegroundOnly(config,
		m_stagedRuntimeSettings.shortcutsForegroundOnly, error))
		return false;
	if (getApplicationValue("capture_device", value))
	{
		m_stagedRuntimeSettings.hasCaptureDevice = true;
		m_stagedRuntimeSettings.captureDevice = CString(value.c_str());
		bool discovered = false;
		for (int index = 0; index < m_captureDeviceCombo.GetCount(); ++index)
		{
			CString name;
			m_captureDeviceCombo.GetLBText(index, name);
			if (name.CompareNoCase(m_stagedRuntimeSettings.captureDevice) == 0)
			{
				discovered = true;
				break;
			}
		}
		if (!discovered)
			return invalid("capture_device (not discovered)", value);
	}
	if (getApplicationValue("capture_input", value))
	{
		m_stagedRuntimeSettings.hasCaptureInput = true;
		m_stagedRuntimeSettings.captureInput = CString(value.c_str());
	}
	if (getApplicationValue("renderer", value))
	{
		m_stagedRuntimeSettings.hasRenderer = true;
		m_stagedRuntimeSettings.renderer = CString(value.c_str());
		bool discovered = false;
		for (int index = 0; index < m_rendererCombo.GetCount(); ++index)
		{
			const RendererId* renderer = reinterpret_cast<const RendererId*>(
				m_rendererCombo.GetItemData(index));
			if (renderer && renderer->MatchesConfiguredName(
				m_stagedRuntimeSettings.renderer))
			{
				discovered = true;
				break;
			}
		}
		if (!discovered)
			return invalid("renderer (not discovered)", value);
	}
    if (!getDirectShowValue("frame_offset", value)) value.clear();
    m_stagedRuntimeSettings.hasFrameOffset = true;
    if (!ConfigurationLiveApply::ParseFrameOffset(ConfigFile::NormalizeName(value),
        m_stagedRuntimeSettings.frameOffsetAuto, m_stagedRuntimeSettings.frameOffsetMs))
        return invalid("frame_offset", value);
	auto stageVideoConversion = [&invalid](const std::string& raw,
		VideoConversionOverride& destination) -> bool
	{
		const std::string token = ConfigFile::NormalizeName(raw);
		if (token == "none" || token == "off")
			destination = VideoConversionOverride::VIDEOCONVERSION_NONE;
		else if (token == "v210_to_p010" || token == "uyvy_to_p010")
			destination = VideoConversionOverride::VIDEOCONVERSION_V210_TO_P010;
		else return invalid("video_conversion", raw);
		return true;
	};
	if (getBackendInputValue(false, "video_conversion", value))
	{
		m_stagedRuntimeSettings.hasDirectShowVideoConversion = true;
		if (!stageVideoConversion(value,
			m_stagedRuntimeSettings.directShowVideoConversion)) return false;
	}
	if (getBackendInputValue(true, "video_conversion", value))
	{
		m_stagedRuntimeSettings.hasVpRendererVideoConversion = true;
		if (!stageVideoConversion(value,
			m_stagedRuntimeSettings.vpRendererVideoConversion)) return false;
	}
	auto stageContainerColorSpace = [&invalid](const std::string& raw,
		ColorSpace& destination) -> bool
	{
		const std::map<std::string, ColorSpace> values = {
			{ "auto", ColorSpace::UNKNOWN }, { "follow_input", ColorSpace::UNKNOWN },
			{ "bt2020", ColorSpace::BT_2020 }, { "p3_d65", ColorSpace::P3_D65 },
			{ "p3_dci", ColorSpace::P3_DCI }, { "p3_d60", ColorSpace::P3_D60 },
			{ "rec709", ColorSpace::REC_709 },
			{ "rec601_525", ColorSpace::REC_601_525 },
			{ "rec601_625", ColorSpace::REC_601_625 } };
		const auto found = values.find(ConfigFile::NormalizeName(raw));
		if (found == values.end()) return invalid("container_colorspace", raw);
		destination = found->second;
		return true;
	};
	if (getBackendInputValue(false, "container_colorspace", value))
	{
		m_stagedRuntimeSettings.hasDirectShowContainerColorSpace = true;
		if (!stageContainerColorSpace(value,
			m_stagedRuntimeSettings.directShowContainerColorSpace)) return false;
	}
	if (getBackendInputValue(true, "container_colorspace", value))
	{
		m_stagedRuntimeSettings.hasVpRendererContainerColorSpace = true;
		if (!stageContainerColorSpace(value,
			m_stagedRuntimeSettings.vpRendererContainerColorSpace)) return false;
	}
	auto stageHdrColorSpace = [&invalid](const std::string& raw,
		HdrColorspaceOptions& destination) -> bool
	{
		const std::map<std::string, HdrColorspaceOptions> values = {
			{ "follow_input", HdrColorspaceOptions::HDR_COLORSPACE_FOLLOW_INPUT },
			{ "follow_input_lldv", HdrColorspaceOptions::HDR_COLORSPACE_FOLLOW_INPUT_LLDV },
			{ "follow_container", HdrColorspaceOptions::HDR_COLORSPACE_FOLLOW_CONTAINER },
			{ "bt2020", HdrColorspaceOptions::HDR_COLORSPACE_BT2020 },
			{ "p3", HdrColorspaceOptions::HDR_COLORSPACE_P3 },
			{ "rec709", HdrColorspaceOptions::HDR_COLORSPACE_REC709 } };
		const auto found = values.find(ConfigFile::NormalizeName(raw));
		if (found == values.end()) return invalid("hdr_colorspace", raw);
		destination = found->second;
		return true;
	};
	if (getBackendInputValue(false, "hdr_colorspace", value))
	{
		m_stagedRuntimeSettings.hasDirectShowHdrColorSpace = true;
		if (!stageHdrColorSpace(value,
			m_stagedRuntimeSettings.directShowHdrColorSpace)) return false;
	}
	if (getBackendInputValue(true, "hdr_colorspace", value))
	{
		m_stagedRuntimeSettings.hasVpRendererHdrColorSpace = true;
		if (!stageHdrColorSpace(value,
			m_stagedRuntimeSettings.vpRendererHdrColorSpace)) return false;
	}
	auto stageHdrLuminance = [&invalid](const std::string& raw,
		HdrLuminanceOptions& destination) -> bool
	{
		const std::map<std::string, HdrLuminanceOptions> values = {
			{ "follow_input", HdrLuminanceOptions::HDR_LUMINANCE_FOLLOW_INPUT },
			{ "follow_input_lldv", HdrLuminanceOptions::HDR_LUMINANCE_FOLLOW_INPUT_LLDV },
			{ "hdr_luminance_user", HdrLuminanceOptions::HDR_LUMINANCE_USER },
			{ "user", HdrLuminanceOptions::HDR_LUMINANCE_USER } };
		const auto found = values.find(ConfigFile::NormalizeName(raw));
		if (found == values.end()) return invalid("hdr_luminance", raw);
		destination = found->second;
		return true;
	};
	if (getBackendInputValue(false, "hdr_luminance", value))
	{
		m_stagedRuntimeSettings.hasDirectShowHdrLuminance = true;
		if (!stageHdrLuminance(value,
			m_stagedRuntimeSettings.directShowHdrLuminance)) return false;
	}
	if (getBackendInputValue(true, "hdr_luminance", value))
	{
		m_stagedRuntimeSettings.hasVpRendererHdrLuminance = true;
		if (!stageHdrLuminance(value,
			m_stagedRuntimeSettings.vpRendererHdrLuminance)) return false;
	}
	if (getDirectShowValue("renderer_start_stop_time_method", value))
	{
		const std::string token = ConfigFile::NormalizeName(value);
		const std::map<std::string, DirectShowStartStopTimeMethod> values = {
			{ "clock_smart", DirectShowStartStopTimeMethod::DS_SSTM_CLOCK_SMART },
			{ "clock_smart2", DirectShowStartStopTimeMethod::DS_SSTM_CLOCK_SMART2 },
			{ "clock_theo", DirectShowStartStopTimeMethod::DS_SSTM_CLOCK_THEO },
			{ "clock_clock", DirectShowStartStopTimeMethod::DS_SSTM_CLOCK_CLOCK },
			{ "theo_theo", DirectShowStartStopTimeMethod::DS_SSTM_THEO_THEO },
			{ "rational_rational", DirectShowStartStopTimeMethod::DS_SSTM_RATIONAL_RATIONAL },
			{ "clock_rational", DirectShowStartStopTimeMethod::DS_SSTM_CLOCK_RATIONAL },
			{ "clock_none", DirectShowStartStopTimeMethod::DS_SSTM_CLOCK_NONE },
			{ "theo_none", DirectShowStartStopTimeMethod::DS_SSTM_THEO_NONE },
			{ "none", DirectShowStartStopTimeMethod::DS_SSTM_NONE } };
		const auto found = values.find(token);
		if (found == values.end()) return invalid("renderer_start_stop_time_method", value);
		m_stagedRuntimeSettings.hasDirectShowTimeMethod = true;
		m_stagedRuntimeSettings.directShowTimeMethod = found->second;
	}
	if (getDirectShowValue("renderer_nominal_range", value))
	{
		const std::string token = ConfigFile::NormalizeName(value);
		const std::map<std::string, DXVA_NominalRange> values = {
			{ "auto", DXVA_NominalRange::DXVA_NominalRange_Unknown },
			{ "full", DXVA_NominalRange::DXVA_NominalRange_0_255 },
			{ "limited", DXVA_NominalRange::DXVA_NominalRange_16_235 },
			{ "small", DXVA_NominalRange::DXVA_NominalRange_48_208 } };
		const auto found = values.find(token);
		if (found == values.end()) return invalid("renderer_nominal_range", value);
		m_stagedRuntimeSettings.hasNominalRange = true;
		m_stagedRuntimeSettings.nominalRange = found->second;
	}
	if (getDirectShowValue("renderer_transfer_function", value))
	{
		const std::string token = ConfigFile::NormalizeName(value);
		const std::map<std::string, DXVA_VideoTransferFunction> values = {
			{ "auto", DXVA_VideoTransferFunction::DXVA_VideoTransFunc_Unknown },
			{ "pq", DIRECTSHOW_VIDEOTRANSFUNC_2084 },
			{ "rec709", DXVA_VideoTransferFunction::DXVA_VideoTransFunc_22_709 },
			{ "bt2020_const", DIRECTSHOW_VIDEOTRANSFUNC_2020_const },
			{ "gamma_1.8", DXVA_VideoTransferFunction::DXVA_VideoTransFunc_18 },
			{ "gamma_2.0", DXVA_VideoTransferFunction::DXVA_VideoTransFunc_20 },
			{ "gamma_2.2", DXVA_VideoTransferFunction::DXVA_VideoTransFunc_22 },
			{ "gamma_2.6", DIRECTSHOW_VIDEOTRANSFUNC_26 },
			{ "gamma_2.8", DXVA_VideoTransferFunction::DXVA_VideoTransFunc_28 },
			{ "linear_rgb", DXVA_VideoTransferFunction::DXVA_VideoTransFunc_10 },
			{ "204m", DXVA_VideoTransferFunction::DXVA_VideoTransFunc_22_240M },
			{ "8bit_gamma_2.2", DXVA_VideoTransferFunction::DXVA_VideoTransFunc_22_8bit_sRGB },
			{ "log_100_1", DIRECTSHOW_VIDEOTRANSFUNC_Log_100 },
			{ "log_316_1", DIRECTSHOW_VIDEOTRANSFUNC_Log_316 },
			{ "bt2020", DIRECTSHOW_VIDEOTRANSFUNC_2020 },
			{ "hybrid_log_gamma", DIRECTSHOW_VIDEOTRANSFUNC_HLG } };
		const auto found = values.find(token);
		if (found == values.end()) return invalid("renderer_transfer_function", value);
		m_stagedRuntimeSettings.hasTransferFunction = true;
		m_stagedRuntimeSettings.transferFunction = found->second;
	}
	if (getDirectShowValue("renderer_transfer_matrix", value))
	{
		const std::string token = ConfigFile::NormalizeName(value);
		const std::map<std::string, DXVA_VideoTransferMatrix> values = {
			{ "auto", DXVA_VideoTransferMatrix::DXVA_VideoTransferMatrix_Unknown },
			{ "bt2020_10", DIRECTSHOW_VIDEOTRANSFERMATRIX_BT2020_10 },
			{ "bt2020_12", DIRECTSHOW_VIDEOTRANSFERMATRIX_BT2020_12 },
			{ "bt709", DXVA_VideoTransferMatrix::DXVA_VideoTransferMatrix_BT709 },
			{ "bt601", DXVA_VideoTransferMatrix::DXVA_VideoTransferMatrix_BT601 },
			{ "240m", DXVA_VideoTransferMatrix::DXVA_VideoTransferMatrix_SMPTE240M },
			{ "fcc", DIRECTSHOW_VIDEOTRANSFERMATRIX_FCC },
			{ "ycgco", DIRECTSHOW_VIDEOTRANSFERMATRIX_YCgCo } };
		const auto found = values.find(token);
		if (found == values.end()) return invalid("renderer_transfer_matrix", value);
		m_stagedRuntimeSettings.hasTransferMatrix = true;
		m_stagedRuntimeSettings.transferMatrix = found->second;
	}
	if (getDirectShowValue("renderer_primaries", value))
	{
		const std::string token = ConfigFile::NormalizeName(value);
		const std::map<std::string, DXVA_VideoPrimaries> values = {
			{ "auto", DXVA_VideoPrimaries::DXVA_VideoPrimaries_Unknown },
			{ "bt2020", DIRECTSHOW_VIDEOPRIMARIES_BT2020 },
			{ "dci-p3", DIRECTSHOW_VIDEOPRIMARIES_DCI_P3 },
			{ "bt709", DXVA_VideoPrimaries::DXVA_VideoPrimaries_BT709 },
			{ "ntsc_sysm", DXVA_VideoPrimaries::DXVA_VideoPrimaries_BT470_2_SysM },
			{ "ntsc_sysbg", DXVA_VideoPrimaries::DXVA_VideoPrimaries_BT470_2_SysBG },
			{ "cie1931_zyx", DIRECTSHOW_VIDEOPRIMARIES_XYZ },
			{ "aces", DIRECTSHOW_VIDEOPRIMARIES_ACES } };
		const auto found = values.find(token);
		if (found == values.end()) return invalid("renderer_primaries", value);
		m_stagedRuntimeSettings.hasPrimaries = true;
		m_stagedRuntimeSettings.primaries = found->second;
	}
	for (const char* section : { "general", "command_line" })
	{
		if (!config.TryGetString(section, "scene_detect", value) &&
			!config.TryGetString(section, "scene", value))
			continue;
		bool enabled = false;
		if (!config.TryGetBool(section, config.TryGetString(section,
			"scene_detect", value) ? "scene_detect" : "scene", enabled))
			return invalid("scene_detect", value);
		m_stagedRuntimeSettings.hasSceneDetect = true;
		m_stagedRuntimeSettings.sceneDetect = enabled;
		break;
	}
	return true;
}

void CVideoProcessorDlg::PublishStagedFullscreenMonitorSelection()
{
	if (!m_stagedRuntimeSettings.hasFullscreenMonitorName)
		return;
	const CString previousSelection = m_fullscreenMonitorName;
	FullscreenMonitorName(m_stagedRuntimeSettings.fullscreenMonitorName);
	DebugLog::Log(
		"Configuration fullscreen monitor selection published: previous='%S' current='%S' effect=next-fullscreen",
		previousSelection.IsEmpty() ? L"(default)" : previousSelection.GetString(),
		m_fullscreenMonitorName.IsEmpty() ? L"(default)" :
			m_fullscreenMonitorName.GetString());
}

void CVideoProcessorDlg::PublishStagedRuntimeSettings()
{
	const auto sessionPresentation =
		ConfigurationLiveApply::PreserveSessionPresentation(
			m_hideUI,
			m_rendererFullscreenCheck.GetCheck() == BST_CHECKED);
	auto selectData = [](CComboBox& combo, DWORD_PTR value)
	{
		for (int index = 0; index < combo.GetCount(); ++index)
			if (combo.GetItemData(index) == value)
			{
				combo.SetCurSel(index);
				return true;
			}
		return false;
	};
	const unsigned int previousProfileDisplaySeconds =
		m_profileChangeDisplaySeconds;
	m_profileChangeDisplaySeconds =
		m_stagedRuntimeSettings.profileChangeDisplaySeconds;
	if (m_profileChangeDisplaySeconds == 0)
		ClearProfileChangeOverlay();
	if (previousProfileDisplaySeconds != m_profileChangeDisplaySeconds)
		DebugLog::Log(
			"Profile change display setting applied live: previous_seconds=%u current_seconds=%u enabled=%d",
			previousProfileDisplaySeconds, m_profileChangeDisplaySeconds,
			m_profileChangeDisplaySeconds != 0 ? 1 : 0);
	if (m_stagedRuntimeSettings.hasCaptureDevice)
	{
		for (int index = 0; index < m_captureDeviceCombo.GetCount(); ++index)
		{
			CString name;
			m_captureDeviceCombo.GetLBText(index, name);
			if (name.CompareNoCase(m_stagedRuntimeSettings.captureDevice) != 0)
				continue;
			m_captureDeviceCombo.SetCurSel(index);
			m_initialCaptureDevice = name;
			DebugLog::Log(
				"Configuration runtime capture selection published: device=%S index=%d",
				name.GetString(), index + 1);
			break;
		}
	}
	if (m_stagedRuntimeSettings.hasCaptureInput)
	{
		m_initialCaptureInput = m_stagedRuntimeSettings.captureInput;
		DebugLog::Log(
			"Configuration runtime capture input published: input=%S",
			m_initialCaptureInput.GetString());
	}
	const std::wstring savedRenderer = m_stagedRuntimeSettings.hasRenderer ?
		std::wstring(m_stagedRuntimeSettings.renderer.GetString()) :
		std::wstring();
	const auto rendererDecision =
		ConfigurationLiveApply::ResolveRendererPublication(
			savedRenderer,
			std::wstring(m_sessionRendererOverride.GetString()),
			std::wstring(m_acceptedRendererName.GetString()),
			m_stagedEditorApply, m_stagedRendererChanged);
	bool rendererSelected = rendererDecision.renderer.empty();
	if (!rendererDecision.renderer.empty())
	{
		for (int index = 0; index < m_rendererCombo.GetCount(); ++index)
		{
			const RendererId* renderer = reinterpret_cast<const RendererId*>(
				m_rendererCombo.GetItemData(index));
			if (renderer && renderer->MatchesConfiguredName(
				CString(rendererDecision.renderer.c_str())))
			{
				m_rendererCombo.SetCurSel(index);
				rendererSelected = true;
				break;
			}
		}
		if (!rendererSelected)
			DebugLog::Log(
				"Configuration runtime renderer retained: requested=%S source=%d failure=not-discovered",
				rendererDecision.renderer.c_str(),
				static_cast<int>(rendererDecision.source));
	}
	if (rendererSelected && m_stagedEditorApply &&
		m_stagedRendererChanged && !rendererDecision.renderer.empty())
	{
		m_sessionRendererOverride = rendererDecision.renderer.c_str();
		DebugLog::Log(
			"Session renderer override replaced by editor apply: renderer=%S",
			m_sessionRendererOverride.GetString());
	}
	if (m_stagedRuntimeSettings.hasFrameOffset)
	{
		m_timingClockFrameOffsetAutoCheck.SetCheck(
			m_stagedRuntimeSettings.frameOffsetAuto ? BST_CHECKED : BST_UNCHECKED);
		const int offset = m_stagedRuntimeSettings.frameOffsetAuto ?
			CalculateAutoFrameOffset() : m_stagedRuntimeSettings.frameOffsetMs;
        // Keep the DirectShow setting even while Auto is neutral for Alpha.
        m_directShowFrameOffsetMs = m_stagedRuntimeSettings.frameOffsetMs;
		SetTimingClockFrameOffsetMs(offset);
		if (m_captureDevice)
			m_captureDevice->SetFrameOffsetMs(IsAlphaRendererSelected() ? 0 : offset);
	}
	if (m_stagedRuntimeSettings.hasDirectShowVideoConversion)
		m_directShowVideoConversionOverride =
			m_stagedRuntimeSettings.directShowVideoConversion;
	if (m_stagedRuntimeSettings.hasVpRendererVideoConversion)
		m_vpRendererVideoConversionOverride =
			m_stagedRuntimeSettings.vpRendererVideoConversion;
	if (m_stagedRuntimeSettings.hasDirectShowContainerColorSpace)
		m_directShowContainerColorSpace =
			m_stagedRuntimeSettings.directShowContainerColorSpace;
	if (m_stagedRuntimeSettings.hasVpRendererContainerColorSpace)
		m_vpRendererContainerColorSpace =
			m_stagedRuntimeSettings.vpRendererContainerColorSpace;
	if (m_stagedRuntimeSettings.hasDirectShowHdrColorSpace)
		m_directShowHDRColorSpaceOption =
			m_stagedRuntimeSettings.directShowHdrColorSpace;
	if (m_stagedRuntimeSettings.hasVpRendererHdrColorSpace)
		m_vpRendererHDRColorSpaceOption =
			m_stagedRuntimeSettings.vpRendererHdrColorSpace;
	if (m_stagedRuntimeSettings.hasDirectShowHdrLuminance)
		m_directShowHDRLuminanceOption =
			m_stagedRuntimeSettings.directShowHdrLuminance;
	if (m_stagedRuntimeSettings.hasVpRendererHdrLuminance)
		m_vpRendererHDRLuminanceOption =
			m_stagedRuntimeSettings.vpRendererHdrLuminance;
	if (m_stagedRuntimeSettings.hasDirectShowTimeMethod)
		selectData(m_rendererDirectShowStartStopTimeMethodCombo,
			static_cast<DWORD_PTR>(m_stagedRuntimeSettings.directShowTimeMethod));
	if (m_stagedRuntimeSettings.hasNominalRange)
		selectData(m_rendererNominalRangeCombo,
			static_cast<DWORD_PTR>(m_stagedRuntimeSettings.nominalRange));
	if (m_stagedRuntimeSettings.hasTransferFunction)
		selectData(m_rendererTransferFunctionCombo,
			static_cast<DWORD_PTR>(m_stagedRuntimeSettings.transferFunction));
	if (m_stagedRuntimeSettings.hasTransferMatrix)
		selectData(m_rendererTransferMatrixCombo,
			static_cast<DWORD_PTR>(m_stagedRuntimeSettings.transferMatrix));
	if (m_stagedRuntimeSettings.hasPrimaries)
		selectData(m_rendererPrimariesCombo,
			static_cast<DWORD_PTR>(m_stagedRuntimeSettings.primaries));
	if (m_stagedRuntimeSettings.hasSceneDetect)
	{
		m_sceneAwareTimingCorrection = m_stagedRuntimeSettings.sceneDetect;
		m_rendererSceneCorrectionModeCombo.SetCurSel(
			m_sceneAwareTimingCorrection ? 1 : 0);
	}
	UpdateRendererBackendUi();
	UpdateTimingClockFrameOffsetAvailability();
	UpdateSceneCorrectionModeUi();
	// Live Apply publishes restart-class runtime settings, never presentation
	// defaults. Retain the operator's current Video Only and View choices even
	// if those fields are present in the newly accepted configuration.
	m_hideUI = sessionPresentation.videoOnly;
	m_rendererFullscreenCheck.SetCheck(
		sessionPresentation.fullscreen ? BST_CHECKED : BST_UNCHECKED);
	DebugLog::Log(
		"Configuration runtime settings published: renderer=%S renderer_source=%d saved_renderer=%S session_renderer=%S accepted_renderer=%S alpha_selected=%d conversion=%d directshow_conversion=%d vp_conversion=%d active_conversion=%d frame_offset=%d metadata=%d directshow=%d presentation_retained=1 video_only=%d fullscreen=%d",
		rendererDecision.renderer.empty() ? L"(retained)" :
			rendererDecision.renderer.c_str(),
		static_cast<int>(rendererDecision.source),
		savedRenderer.empty() ? L"(none)" : savedRenderer.c_str(),
		m_sessionRendererOverride.IsEmpty() ? L"(none)" :
			m_sessionRendererOverride.GetString(),
		m_acceptedRendererName.IsEmpty() ? L"(none)" :
			m_acceptedRendererName.GetString(),
		IsAlphaRendererSelected() ? 1 : 0,
		(m_stagedRuntimeSettings.hasDirectShowVideoConversion ||
			m_stagedRuntimeSettings.hasVpRendererVideoConversion) ? 1 : 0,
		static_cast<int>(m_directShowVideoConversionOverride),
		static_cast<int>(m_vpRendererVideoConversionOverride),
		static_cast<int>(IsAlphaRendererSelected() ?
			m_vpRendererVideoConversionOverride :
			m_directShowVideoConversionOverride),
		m_stagedRuntimeSettings.hasFrameOffset ? 1 : 0,
		(m_stagedRuntimeSettings.hasDirectShowContainerColorSpace ||
			m_stagedRuntimeSettings.hasVpRendererContainerColorSpace ||
			m_stagedRuntimeSettings.hasDirectShowHdrColorSpace ||
			m_stagedRuntimeSettings.hasVpRendererHdrColorSpace ||
			m_stagedRuntimeSettings.hasDirectShowHdrLuminance ||
			m_stagedRuntimeSettings.hasVpRendererHdrLuminance) ? 1 : 0,
		(m_stagedRuntimeSettings.hasDirectShowTimeMethod ||
			m_stagedRuntimeSettings.hasNominalRange ||
			m_stagedRuntimeSettings.hasTransferFunction ||
			m_stagedRuntimeSettings.hasTransferMatrix ||
			m_stagedRuntimeSettings.hasPrimaries) ? 1 : 0,
		m_hideUI ? 1 : 0,
		m_rendererFullscreenCheck.GetCheck() == BST_CHECKED ? 1 : 0);
}

void CVideoProcessorDlg::RestoreAcceptedRendererSelectionAfterReloadFailure()
{
	const CString& fallbackRenderer = m_sessionRendererOverride.IsEmpty() ?
		m_acceptedRendererName : m_sessionRendererOverride;
	if (fallbackRenderer.IsEmpty())
		return;
	const int requestedIndex = m_rendererCombo.GetCurSel();
	CString requestedName;
	if (requestedIndex >= 0)
		m_rendererCombo.GetLBText(requestedIndex, requestedName);
	for (int index = 0; index < m_rendererCombo.GetCount(); ++index)
	{
		const RendererId* renderer = reinterpret_cast<const RendererId*>(
			m_rendererCombo.GetItemData(index));
		if (!renderer || !renderer->MatchesConfiguredName(fallbackRenderer))
			continue;
		const bool differs = index != requestedIndex;
		if (!ConfigurationLiveApply::
			ShouldRestoreAcceptedRendererAfterReload(
				false, true, differs))
			return;
		m_rendererCombo.SetCurSel(index);
		UpdateRendererBackendUi();
		DebugLog::Log(
			"Configuration reload fallback restored session renderer: requested=%S fallback=%S session_override=%d index=%d",
			requestedName.IsEmpty() ? L"(none)" : requestedName.GetString(),
			fallbackRenderer.GetString(),
			m_sessionRendererOverride.IsEmpty() ? 0 : 1, index + 1);
		return;
	}
	DebugLog::Log(
		"Configuration reload fallback could not restore session renderer: fallback=%S failure=not-discovered",
		fallbackRenderer.GetString());
}

bool CVideoProcessorDlg::ReplaceStagedAccelerators()
{
	if (!m_stagedAccelerator)
		return false;
	HACCEL previous = m_accelerator;
	m_accelerator = m_stagedAccelerator;
	m_stagedAccelerator = nullptr;
	m_shaderShortcutRules = std::move(m_stagedShaderShortcutRules);
	m_shaderShortcutKeys = std::move(m_stagedShaderShortcutKeys);
	m_displayRuleShortcutRules =
		std::move(m_stagedDisplayRuleShortcutRules);
	m_rendererShortcutIndices =
		std::move(m_stagedRendererShortcutIndices);
	m_unifiedProfileShortcutKeys =
		std::move(m_stagedUnifiedProfileShortcutKeys);
	m_configuredAccelerators =
		std::move(m_stagedConfiguredAccelerators);
	m_shortcutsForegroundOnly =
		m_stagedRuntimeSettings.shortcutsForegroundOnly;
	if (previous)
		DestroyAcceleratorTable(previous);
	StartGlobalShortcutObserver();
	DebugLog::Log("Shortcut focus policy applied live: foreground_only=%d",
		m_shortcutsForegroundOnly ? 1 : 0);
	return true;
}

bool CVideoProcessorDlg::PublishStagedShortcutsOnly()
{
	if (!m_stagedConfiguration || !m_stagedAccelerator)
	{
		DebugLog::Log(
			"Configuration shortcut publication retained last-known-good: identity=%s failure=missing-staged-accelerators shortcuts=retained renderer=retained capture=retained queues=retained",
			m_stagedConfigurationIdentity.c_str());
		ClearStagedConfiguration();
		return false;
	}
	// Profile shortcut commands are resolved by the runtime model after the
	// accelerator dispatch. Refresh that model from the same staged file, but
	// deliberately do not apply its renderer/queue snapshot on this path.
	UnifiedProfileRuntime::RefreshResult profileResult;
	std::string error;
	const bool profileReady = m_profileRuntime.IsInitialized() ?
		m_profileRuntime.Reload(*m_stagedConfiguration,
			GetUnifiedProfileSourceLookup(), profileResult, error) :
		m_profileRuntime.Initialize(*m_stagedConfiguration,
			GetUnifiedProfileSourceLookup(), error);
	if (!profileReady)
	{
		DebugLog::Log(
			"Configuration shortcut publication retained last-known-good: identity=%s failure=profile-model-refresh detail=%s shortcuts=retained renderer=retained capture=retained queues=retained",
			m_stagedConfigurationIdentity.c_str(), error.c_str());
		ClearStagedConfiguration();
		return false;
	}
	if (!ReplaceStagedAccelerators())
	{
		DebugLog::Log(
			"Configuration shortcut publication retained last-known-good: identity=%s failure=accelerator-swap shortcuts=retained renderer=retained capture=retained queues=retained",
			m_stagedConfigurationIdentity.c_str());
		ClearStagedConfiguration();
		return false;
	}
	m_configurationSnapshot =
		CaptureConfigurationSnapshot(*m_stagedConfiguration);
	DebugLog::Log(
		"Configuration shortcut publication complete: identity=%s shortcuts=replaced renderer=retained capture=retained queues=retained",
		m_stagedConfigurationIdentity.c_str());
	ClearStagedConfiguration();
	return true;
}

bool CVideoProcessorDlg::PublishStagedConfiguration(bool replaceAccelerators)
{
	if (!m_stagedConfiguration)
		return true;
	UnifiedProfileRuntime::RefreshResult result;
	std::string error;
	if (m_profileRuntime.IsInitialized())
	{
		if (!m_profileRuntime.Reload(*m_stagedConfiguration,
			GetUnifiedProfileSourceLookup(), result, error,
			m_stagedConfigurationAction == ConfigurationApplyPolicy::Action::ApplyState))
		{
			DebugLog::Log(
				"Configuration publication retained last-known-good: identity=%s failure=%s shortcuts=retained",
				m_stagedConfigurationIdentity.c_str(), error.c_str());
			ClearStagedConfiguration();
			return false;
		}
	}
	else if (!m_profileRuntime.Initialize(*m_stagedConfiguration,
		GetUnifiedProfileSourceLookup(), error))
	{
		DebugLog::Log(
			"Configuration publication retained last-known-good: identity=%s failure=%s shortcuts=retained",
			m_stagedConfigurationIdentity.c_str(), error.c_str());
		ClearStagedConfiguration();
		return false;
	}
	else
	{
		result.changed = true;
		result.snapshot = m_profileRuntime.GetSnapshot();
	}

	if (replaceAccelerators)
	{
		if (!ReplaceStagedAccelerators())
		{
			DebugLog::Log(
				"Configuration publication retained last-known-good: identity=%s failure=missing-staged-accelerators",
				m_stagedConfigurationIdentity.c_str());
			ClearStagedConfiguration();
			return false;
		}
	}

	PublishStagedRuntimeSettings();
	m_configurationSnapshot =
		CaptureConfigurationSnapshot(*m_stagedConfiguration);
	// Profile labels and option counts may change without changing the selected
	// profile identifiers. Rebuild their cached presentation from the newly
	// published configuration on the next overlay update.
	m_profileChangeOverlaySelectionResolutionInitialized = false;
	const auto published = result.snapshot ? result.snapshot : m_profileRuntime.GetSnapshot();
	if (m_stagedConfigurationAction == ConfigurationApplyPolicy::Action::ApplyState &&
		!result.rendererChanged)
	{
		PublishActiveProfileStatus();
		PublishProfileChangeOverlay(published);
	}
	else
	{
		ApplyUnifiedProfileSnapshot(published,
			m_stagedConfigurationAction == ConfigurationApplyPolicy::Action::ResetQueues ||
			m_stagedConfigurationAction == ConfigurationApplyPolicy::Action::ApplyProfiles ||
			(m_stagedConfigurationAction == ConfigurationApplyPolicy::Action::ApplyState &&
				result.rendererChanged));
	}
	ScheduleUnifiedProfileActions(result.actions);
	DebugLog::Log(
		"Configuration publication complete: identity=%s action=%s shortcuts=%s",
		m_stagedConfigurationIdentity.c_str(),
		ConfigurationApplyPolicy::ActionLabel(m_stagedConfigurationAction),
		replaceAccelerators ? "replaced" : "retained");
	ClearStagedConfiguration();
	return true;
}

void CVideoProcessorDlg::ClearStagedConfiguration()
{
	if (m_stagedAccelerator)
		DestroyAcceleratorTable(m_stagedAccelerator);
	m_stagedAccelerator = nullptr;
	m_stagedConfiguration.reset();
	m_stagedConfiguredAccelerators.clear();
	m_stagedShaderShortcutRules.clear();
	m_stagedShaderShortcutKeys.clear();
	m_stagedDisplayRuleShortcutRules.clear();
	m_stagedRendererShortcutIndices.clear();
	m_stagedUnifiedProfileShortcutKeys.clear();
	m_stagedConfigurationIdentity.clear();
	m_stagedLoggingChanged = false;
	m_stagedShortcutsChanged = false;
	m_stagedEditorApply = false;
	m_stagedRendererChanged = false;
	m_stagedConfigurationAction =
		ConfigurationApplyPolicy::Action::SaveOnly;
	m_stagedRuntimeSettings = StagedRuntimeSettings();
}

bool CVideoProcessorDlg::TryGetDisplayRefreshRateOverride(
	double nominalRateHz, double& overrideRateHz, int& matchedNominalRate) const
{
	overrideRateHz = 0.0;
	matchedNominalRate = 0;
	if (m_displayRefreshRateOverridesHz.empty())
		return false;

	const int truncatedRate = static_cast<int>(nominalRateHz);
	auto overrideIt = m_displayRefreshRateOverridesHz.find(truncatedRate);
	if (overrideIt == m_displayRefreshRateOverridesHz.end())
	{
		constexpr double kRefreshRateToleranceHz = 0.5;
		double bestDistance = kRefreshRateToleranceHz + 1.0;
		for (auto candidate = m_displayRefreshRateOverridesHz.begin();
			candidate != m_displayRefreshRateOverridesHz.end(); ++candidate)
		{
			const double distance = fabs(nominalRateHz - candidate->first);
			if (distance <= kRefreshRateToleranceHz && distance < bestDistance)
			{
				overrideIt = candidate;
				bestDistance = distance;
			}
		}
		if (bestDistance > kRefreshRateToleranceHz)
			return false;
	}

	overrideRateHz = overrideIt->second;
	matchedNominalRate = overrideIt->first;
	return overrideRateHz > 0.0;
}

CVideoProcessorDlg::~CVideoProcessorDlg()
{
	m_configurationRpcServer.Stop();
	KillTimer(PROFILE_CHANGE_OVERLAY_TIMER_ID);
	KillTimer(ANALYSIS_DIAGNOSTIC_STATUS_TIMER_ID);
	ClearStagedConfiguration();
	if (m_fullScreenVideoWindow &&
		::IsWindow(m_fullScreenVideoWindow->GetHWND()))
		::EnableWindow(m_fullScreenVideoWindow->GetHWND(), TRUE);
	if (GetSafeHwnd()) ::EnableWindow(GetSafeHwnd(), TRUE);
	StopGlobalShortcutObserver();
	if (m_rendererResetCoordinator)
		m_rendererResetCoordinator->Close();
	m_rendererRetirementService.RequestClose();
	HANDLE retirementWorker =
		m_rendererRetirementService.NativeThreadHandle();
	if (retirementWorker)
	{
		for (;;)
		{
			const DWORD waitResult = MsgWaitForMultipleObjectsEx(
				1, &retirementWorker, INFINITE, QS_SENDMESSAGE,
				MWMO_INPUTAVAILABLE);
			if (waitResult == WAIT_OBJECT_0)
				break;
			if (waitResult != WAIT_OBJECT_0 + 1)
				break;
			MSG message;
			PeekMessage(
				&message, nullptr, WM_NULL, WM_NULL, PM_NOREMOVE);
		}
	}
	m_rendererRetirementService.Join();

	if (m_livenessWatchdogStopEvent)
		SetEvent(m_livenessWatchdogStopEvent);
	if (m_livenessWatchdogThread.joinable())
		m_livenessWatchdogThread.join();
	if (m_livenessWatchdogStopEvent)
	{
		CloseHandle(m_livenessWatchdogStopEvent);
		m_livenessWatchdogStopEvent = nullptr;
	}
	if (m_unifiedActionCancelEvent)
		SetEvent(m_unifiedActionCancelEvent);
	m_unifiedActionCoalescer.CancelAll();
	for (std::thread& worker : m_unifiedActionWorkers)
		if (worker.joinable()) worker.join();
	m_unifiedActionWorkers.clear();
	if (m_unifiedActionCancelEvent)
	{
		CloseHandle(m_unifiedActionCancelEvent);
		m_unifiedActionCancelEvent = nullptr;
	}

	if (m_accelerator)
	{
		DestroyAcceleratorTable(m_accelerator);
		m_accelerator = nullptr;
	}
	if (m_configurationChangedEvent)
	{
		CloseHandle(m_configurationChangedEvent);
		m_configurationChangedEvent = nullptr;
	}
	for (auto& captureDevice : m_captureDevices)
		(*captureDevice).Release();

	// Capture release above prevents new callbacks and lets any final ingress
	// lease drain. Do not destroy callback/UI state while a reset still retains
	// the renderer and may be returning from third-party graph code. Service
	// synchronous renderer window calls while Join waits, but leave posted UI
	// work queued so teardown cannot re-enter the dialog state machine.
	if (m_rendererResetCoordinator)
	{
		HANDLE joinedEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
		if (!joinedEvent)
		{
			m_rendererResetCoordinator->Join();
		}
		else
		{
			try
			{
				std::thread joiner(
					[this, joinedEvent]()
					{
						m_rendererResetCoordinator->Join();
						SetEvent(joinedEvent);
					});
				for (;;)
				{
					const DWORD waitResult =
						MsgWaitForMultipleObjectsEx(
							1, &joinedEvent, INFINITE,
							QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
					if (waitResult == WAIT_OBJECT_0)
						break;
					if (waitResult != WAIT_OBJECT_0 + 1)
						break;
					MSG message;
					PeekMessage(
						&message, nullptr, WM_NULL, WM_NULL,
						PM_NOREMOVE);
				}
				joiner.join();
			}
			catch (...)
			{
				m_rendererResetCoordinator->Join();
			}
			CloseHandle(joinedEvent);
		}
	}

	// Clean up stats overlay
	if (m_statsOverlay)
	{
		delete m_statsOverlay;
		m_statsOverlay = nullptr;
	}
	if (m_lastStatsData)
	{
		delete m_lastStatsData;
		m_lastStatsData = nullptr;


	}
}

//
// Option handlers
//


void CVideoProcessorDlg::StartFullScreen(bool enabled)
{
	m_rendererFullScreenStart = enabled;
}

void CVideoProcessorDlg::SetCaptureDevice(const CString& initialCaptureDevice)
{

	m_initialCaptureDevice = initialCaptureDevice;
}

void CVideoProcessorDlg::SetCaptureInput(const CString& initialCaptureInput)
{
	m_initialCaptureInput = initialCaptureInput;
}

void CVideoProcessorDlg::HideUI(bool enabled)
{
	m_hideUI = enabled;
	if (enabled)
		m_rendererFullScreenStart = false;
}

void CVideoProcessorDlg::AlwaysWarnPci(bool enabled)
{
	m_alwaysWarnPci = enabled;
}

void CVideoProcessorDlg::StartMinimized(bool enabled)
{
	m_startMinimized = enabled;
}

void CVideoProcessorDlg::SceneDetect(bool enabled)
{
	m_sceneAwareTimingCorrection = enabled;
}

void CVideoProcessorDlg::SceneCorrectionUpstreamSample(bool enabled)
{
	m_sceneCorrectionUpstreamSample = enabled;
}

void CVideoProcessorDlg::SubtitleRepositioning(SubtitleRepositionMode mode)
{
	if (mode != SubtitleRepositionMode::DISABLED)
		DebugLog::Log("Subtitle repositioning request ignored; feature is disabled");
	m_subtitleRepositionMode = SubtitleRepositionMode::DISABLED;
}

void CVideoProcessorDlg::EnableBoundedInvalidCaptureRecovery(bool enabled)
{
	m_invalidCaptureStateGrace.Configure(enabled);
	DebugLog::Log("Invalid capture recovery policy: mode=%s grace_ms=1500 "
		"config=[general].bounded_invalid_capture_recovery startup_only=1",
		enabled ? "bounded" : "legacy");
}

void CVideoProcessorDlg::EnableNewLldvHeuristic(bool enabled)
{
	m_useNewLldvHeuristic = enabled;
}

void CVideoProcessorDlg::EnableDolbyVisionTunnel(bool enabled)
{
	m_enableDolbyVisionTunnel = enabled;
	DebugLog::Log("Dolby Vision RGB tunnel: enabled=%d", enabled ? 1 : 0);
}

void CVideoProcessorDlg::SetLldvMaxCll(double value)
{
	m_lldvMaxCllOverride = value;
}

void CVideoProcessorDlg::SetLldvMaxFall(double value)
{
	m_lldvMaxFallOverride = value;
}

void CVideoProcessorDlg::SetLldvMasteringMinLuminance(double value)
{
	m_lldvMasteringMinLuminanceOverride = value;
}

void CVideoProcessorDlg::SetLldvMasteringMaxLuminance(double value)
{
	m_lldvMasteringMaxLuminanceOverride = value;
}


void CVideoProcessorDlg::WindowedFullScreenMode(bool enabled)
{
	m_windowedFullScreenMode = enabled;
}

void CVideoProcessorDlg::FullscreenMonitorName(const CString& name)
{
	m_fullscreenMonitorName = name;
	m_fullscreenMonitorName.Trim();
	DebugLog::Log(
		"Fullscreen monitor selection configured: requested='%S'",
		m_fullscreenMonitorName.GetString());
}


void CVideoProcessorDlg::DefaultRendererName(const CString& rendererName)
{
	m_defaultRendererName = rendererName;
}


void CVideoProcessorDlg::StartFrameOffsetAuto()
{
    m_frameOffsetAutoStart = true;
    // A later command-line Auto override must replace an earlier fixed value.
    m_directShowFrameOffsetMs = ConfigurationLiveApply::DefaultDirectShowFrameOffsetMs;
    m_defaultFrameOffset = std::to_wstring(m_directShowFrameOffsetMs).c_str();
}


void CVideoProcessorDlg::StartFrameOffset(const CString& frameOffset)
{
    m_frameOffsetAutoStart = false;
	m_defaultFrameOffset = frameOffset;
	m_directShowFrameOffsetMs = _ttoi(frameOffset);
}

void CVideoProcessorDlg::SetQueueSize(const CString& queueSize)
{
	m_defaultQueueSize = queueSize;
	const int capacity = _ttoi(queueSize);
	if (capacity > 0)
	{
		m_directShowQueueCapacity = static_cast<size_t>(capacity);
		m_profileBaseQueueCapacity = static_cast<size_t>(capacity);
	}
}

void CVideoProcessorDlg::SetQueueResetDelaySeconds(const CString& value)
{
	const int seconds = _ttoi(value);
	if (seconds > 0)
		m_queueResetDelaySeconds = seconds;
}

void CVideoProcessorDlg::SetQueueResetHighWaterPercent(const CString& value)
{
	const int percent = _ttoi(value);
	if (percent > 0 && percent <= 200)
		m_queueResetHighWaterPercent = percent;
}

void CVideoProcessorDlg::DefaultVideoConversionOverride(VideoConversionOverride videoConversionOverride)
{
	m_directShowVideoConversionOverride = videoConversionOverride;
	m_vpRendererVideoConversionOverride = videoConversionOverride;
}


void CVideoProcessorDlg::DefaultContainerColorSpace(ColorSpace containerColorSpace)
{
	m_directShowContainerColorSpace = containerColorSpace;
	m_vpRendererContainerColorSpace = containerColorSpace;
}


void CVideoProcessorDlg::DefaultHDRColorSpace(HdrColorspaceOptions hdrColorSpaceOption)
{
	m_directShowHDRColorSpaceOption = hdrColorSpaceOption;
	m_vpRendererHDRColorSpaceOption = hdrColorSpaceOption;
}


void CVideoProcessorDlg::DefaultHDRLuminance(HdrLuminanceOptions hdrLuminanceOption)
{
	m_directShowHDRLuminanceOption = hdrLuminanceOption;
	m_vpRendererHDRLuminanceOption = hdrLuminanceOption;
}

void CVideoProcessorDlg::SetVideoConversionOff()
{
	const bool vpRenderer = IsAlphaRendererSelected();
	if (vpRenderer)
		m_vpRendererVideoConversionOverride = VideoConversionOverride::VIDEOCONVERSION_NONE;
	else
		m_directShowVideoConversionOverride = VideoConversionOverride::VIDEOCONVERSION_NONE;
	DEBUGLOG("Video conversion command applied: owner=%s value=NONE", vpRenderer ? "vprenderer" : "directshow");
	if (m_rendererVideoConversionCombo.GetCurSel() != 0) {

		m_rendererVideoConversionCombo.SetCurSel(0);
		OnBnClickedCaptureRestart();
	}
}

void CVideoProcessorDlg::SetVideoConversionP010()
{
	const bool vpRenderer = IsAlphaRendererSelected();
	if (vpRenderer)
		m_vpRendererVideoConversionOverride = VideoConversionOverride::VIDEOCONVERSION_V210_TO_P010;
	else
		m_directShowVideoConversionOverride = VideoConversionOverride::VIDEOCONVERSION_V210_TO_P010;
	DEBUGLOG("Video conversion command applied: owner=%s value=V210_TO_P010", vpRenderer ? "vprenderer" : "directshow");
	if (m_rendererVideoConversionCombo.GetCurSel() != 1) {
		m_rendererVideoConversionCombo.SetCurSel(1);
		OnBnClickedCaptureRestart();
	}
}

void CVideoProcessorDlg::DefaultRendererStartStopTimeMethod(DirectShowStartStopTimeMethod dsssTimeMethod)
{
	m_defaultDSSSTimeMethod = dsssTimeMethod;
}

//				dlg.DefaultRendererStartStopTimeMethod(dsssTimeMethod);


void CVideoProcessorDlg::DefaultRendererNominalRange(DXVA_NominalRange nominalRange)
{
	m_defaultNominalRange = nominalRange;
}


void CVideoProcessorDlg::DefaultRendererTransferFunction(DXVA_VideoTransferFunction transferFunction)
{
	m_defaultTransferFunction = transferFunction;
}


void CVideoProcessorDlg::DefaultRendererTransferMatrix(DXVA_VideoTransferMatrix transferMatrix)
{
	m_defaultTransferMatrix = transferMatrix;
}


void CVideoProcessorDlg::DefaultRendererPrimaries(DXVA_VideoPrimaries primaries)
{
	m_defaultPrimaries = primaries;
}

//
// UI-related handlers
//


void CVideoProcessorDlg::OnCaptureDeviceSelected()


{
	const int captureDeviceIndex = m_captureDeviceCombo.GetCurSel();

	if (captureDeviceIndex < 0)
		return;

	// Find input device based on IDeckLink* object
	for (auto& captureDevice : m_captureDevices)
	{
		if (m_captureDeviceCombo.GetItemDataPtr(captureDeviceIndex) == captureDevice.p)
		{
			m_desiredCaptureDevice = captureDevice;
			break;
		}
	}

	UpdateState();
}


void CVideoProcessorDlg::OnCaptureInputSelected()
{
	assert(m_captureDevice);

	const int captureInputIndex = m_captureInputCombo.GetCurSel();
	if (captureInputIndex < 0)
		return;

	const CaptureInputId selectedCaptureInputId = (CaptureInputId)m_captureInputCombo.GetItemData(captureInputIndex);
	assert(selectedCaptureInputId != INVALID_CAPTURE_INPUT_ID);

	m_desiredCaptureInputId = selectedCaptureInputId;

	UpdateState();
}


void CVideoProcessorDlg::OnBnClickedCaptureRestart()
{
	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnBnClickedCaptureRestart()")));

	if (m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_FAILED)
		m_captureDeviceState = CaptureDeviceState::CAPTUREDEVICESTATE_UNKNOWN;

	m_wantToRestartCapture = true;
	UpdateState();
}


void CVideoProcessorDlg::OnBnClickedTimingClockFrameOffsetAutoCheck()
{
	const bool checked = m_timingClockFrameOffsetAutoCheck.GetCheck();

    m_timingClockFrameOffsetEdit.EnableWindow(!checked);
    if (checked)
    {
        const int offset = CalculateAutoFrameOffset();
        if (GetTimingClockFrameOffsetMs() != offset)
        {
            SetTimingClockFrameOffsetMs(offset);
            UpdateTimingClockFrameOffset();
        }
        m_directShowFrameOffsetMs = ConfigurationLiveApply::DefaultDirectShowFrameOffsetMs;
    }
}


void CVideoProcessorDlg::OnEnChangeTimingClockFrameOffset()
{
	// Some renderer/layout notifications can arrive while this edit has focus.
	// Keep its resource-layout rectangle stable without rewriting its text or
	// disturbing the user's caret.
	RestoreFrameOffsetEditLayout();
}


void CVideoProcessorDlg::OnColorSpaceContainerSelected()
{
	BuildPushRestartVideoState();
}


void CVideoProcessorDlg::OnHdrColorSpaceSelected()
{
	BuildPushRestartVideoState();
}


void CVideoProcessorDlg::OnHdrLuminanceSelected()
{
	const int i = m_hdrLuminanceCombo.GetCurSel();
	const bool enableEdit = ((HdrLuminanceOptions)m_hdrLuminanceCombo.GetItemData(i) == HdrLuminanceOptions::HDR_LUMINANCE_USER);

	m_hdrLuminanceMaxCll.EnableWindow(enableEdit);
	m_hdrLuminanceMaxFall.EnableWindow(enableEdit);
	m_hdrLuminanceMasterMin.EnableWindow(enableEdit);
	m_hdrLuminanceMasterMax.EnableWindow(enableEdit);

	BuildPushRestartVideoState();
}


void CVideoProcessorDlg::OnRendererSelected()
{
	EstablishSessionRendererOverrideFromSelection("operator-selection");
	UpdateRendererBackendUi();
	RefreshUnifiedProfilesForRuleContext("renderer-selection");
	OnBnClickedRendererRestart();
}

bool CVideoProcessorDlg::EstablishSessionRendererOverrideFromSelection(
	const char* reason)
{
	const int selection = m_rendererCombo.GetCurSel();
	if (selection < 0)
		return false;
	const RendererId* renderer = reinterpret_cast<const RendererId*>(
		m_rendererCombo.GetItemData(selection));
	if (!renderer)
		return false;
	CString rendererName;
	m_rendererCombo.GetLBText(selection, rendererName);
	if (rendererName.IsEmpty())
		return false;
	m_sessionRendererOverride = rendererName;
	DebugLog::Log(
		"Session renderer override established: reason=%s renderer=%S index=%d accepted=%S",
		reason ? reason : "unknown", m_sessionRendererOverride.GetString(),
		selection + 1, m_acceptedRendererName.IsEmpty() ? L"(none)" :
			m_acceptedRendererName.GetString());
	return true;
}


void CVideoProcessorDlg::OnBnClickedRendererRestart()
{
	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnBnClickedRendererRestart()")));
	if (m_queueLaunchContractTerminalFailure)
	{
		m_queueLaunchContractManualRetryPending = true;
		m_queueLaunchContractTerminalFailure = false;
		DebugLog::Log(
			"DirectShow queue lifecycle manual retry requested: generation=%u",
			m_rendererGeneration.load(std::memory_order_acquire));
	}

	if (m_rendererState == RendererState::RENDERSTATE_FAILED)
		m_rendererState = RendererState::RENDERSTATE_UNKNOWN;

	m_postRendererStartRequiresGraph = true;
	m_wantToRestartRenderer = true;
	const RendererRestartDispatch dispatch = ClassifyRendererRestartDispatch(
		m_rendererConstructionActive, m_rendererRetirementPending);
	if (dispatch != RendererRestartDispatch::DispatchNow)
	{
		DebugLog::Log(
			"Renderer restart intent coalesced: renderer=%S construction_active=%d "
			"retirement_pending=%d action=latest-intent-waits-for-lifecycle-boundary",
			m_sessionRendererOverride.IsEmpty() ? L"(selection)" :
				m_sessionRendererOverride.GetString(),
			m_rendererConstructionActive ? 1 : 0,
			m_rendererRetirementPending ? 1 : 0);
		return;
	}
	UpdateState();
}


void CVideoProcessorDlg::OnRendererVideoConversionSelected()
{
	UpdateSceneCorrectionModeUi();
	OnBnClickedRendererRestart();
}


bool CVideoProcessorDlg::IsP010VideoConversionSelected() const
{
	const int selection = m_rendererVideoConversionCombo.GetCurSel();
	return selection >= 0 &&
		static_cast<VideoConversionOverride>(m_rendererVideoConversionCombo.GetItemData(selection)) ==
			VideoConversionOverride::VIDEOCONVERSION_V210_TO_P010;
}

bool CVideoProcessorDlg::IsAlphaRendererSelected() const
{
	const int selection = m_rendererCombo.GetCurSel();
	if (selection < 0)
		return false;

	const RendererId* renderer = reinterpret_cast<const RendererId*>(
		m_rendererCombo.GetItemData(selection));
	return renderer && renderer->backend == RendererBackend::LIBPLACEBO;
}


bool CVideoProcessorDlg::IsUnifiedActionRendererSelected(
	const RendererProfileConfig::Model::EventAction& action) const
{
	const int selection = m_rendererCombo.GetCurSel();
	return IsUnifiedActionRendererSelectedFor(action,
		selection >= 0 ? selection + 1 : 0, IsAlphaRendererSelected());
}


bool CVideoProcessorDlg::IsUnifiedActionRendererSelectedFor(
	const RendererProfileConfig::Model::EventAction& action,
	int rendererSelectorIndex, bool alphaRenderer) const
{
	return RendererGenerationGate::MatchesRendererTarget(action.renderer,
		action.rendererSelectorIndex, rendererSelectorIndex, alphaRenderer);
}


void CVideoProcessorDlg::UpdateRendererQueueControl(bool directShowSelected)
{
	if (PreserveVpQueueControl(m_queueRendererSelectionInitialized,
		m_videoRenderer != nullptr, m_activeRendererIsDirectShow, directShowSelected))
	{
		DebugLog::Log("Renderer queue control preserved: backend=VP Renderer capacity=%zu",
			GetRendererVideoFrameQueueSizeMax());
		return;
	}

	// The edit is shared by the legacy dialog, but DirectShow construction
	// state is not.  While Alpha is active its visible queue value belongs to
	// Alpha and must never overwrite the retained DirectShow capacity during a
	// backend handoff.
	if (m_queueRendererSelectionInitialized && m_activeRendererIsDirectShow)
		m_directShowQueueCapacity = std::max<size_t>(1,
			GetRendererVideoFrameQueueSizeMax());

	CString queueText;
	queueText.Format(TEXT("%zu"), m_directShowQueueCapacity);
	m_rendererVideoFrameQueueSizeMaxEdit.SetWindowText(queueText);

	m_queueRendererSelectionInitialized = true;
	DebugLog::Log("Renderer queue control selected: hard capacity=%zu source=queue_size",
		m_directShowQueueCapacity);
}


void CVideoProcessorDlg::UpdateSceneCorrectionModeUi()
{
	const bool p010Selected = IsP010VideoConversionSelected();
	m_rendererSceneCorrectionModeCombo.EnableWindow(p010Selected || IsAlphaRendererSelected());

	// Correction method is deliberately not a UI choice.  Alpha has one native
	// method; DirectShow normally uses the advanced upstream-sample method and
	// can opt into Basic only through configuration.
	m_rendererSceneCorrectionModeCombo.SetCurSel(
		m_sceneAwareTimingCorrection ? 1 : 0);
}


void CVideoProcessorDlg::UpdateRendererBackendUi()
{
	bool directShowSelected = true;
	const int selection = m_rendererCombo.GetCurSel();
	if (selection >= 0)
	{
		const RendererId* renderer = reinterpret_cast<const RendererId*>(
			m_rendererCombo.GetItemData(selection));
		directShowSelected =
			renderer && renderer->backend == RendererBackend::DIRECTSHOW;
	}
	UpdateRendererQueueControl(directShowSelected);
	const VideoConversionOverride conversion = directShowSelected ?
		m_directShowVideoConversionOverride : m_vpRendererVideoConversionOverride;
	const ColorSpace containerColorSpace = directShowSelected ?
		m_directShowContainerColorSpace : m_vpRendererContainerColorSpace;
	const HdrColorspaceOptions hdrColorSpace = directShowSelected ?
		m_directShowHDRColorSpaceOption : m_vpRendererHDRColorSpaceOption;
	const HdrLuminanceOptions hdrLuminance = directShowSelected ?
		m_directShowHDRLuminanceOption : m_vpRendererHDRLuminanceOption;
	auto selectData = [](CComboBox& combo, DWORD_PTR value)
	{
		for (int index = 0; index < combo.GetCount(); ++index)
			if (combo.GetItemData(index) == value)
			{
				combo.SetCurSel(index);
				return;
			}
	};
	selectData(m_rendererVideoConversionCombo, static_cast<DWORD_PTR>(conversion));
	selectData(m_colorspaceContainerCombo, static_cast<DWORD_PTR>(containerColorSpace));
	selectData(m_hdrColorspaceCombo, static_cast<DWORD_PTR>(hdrColorSpace));
	selectData(m_hdrLuminanceCombo, static_cast<DWORD_PTR>(hdrLuminance));

	// Start/Stop describes DirectShow sample timestamps. Those timestamps pace
	// the downstream DirectShow queue, but do not exist in the in-process
	// renderer, whose FIFO is paced by its D3D swapchain.
	m_rendererDirectShowStartStopTimeMethodCombo.EnableWindow(directShowSelected);
	if (CWnd* label = GetDlgItem(IDC_STATIC_RENDERER_START_STOP_LABEL))
		label->EnableWindow(directShowSelected);
	if (CWnd* group = GetDlgItem(IDC_STATIC_RENDERER_TIMING_GROUP))
		group->EnableWindow(directShowSelected);

	// These controls override metadata attached to DirectShow media samples.
	// Preserve the configured values while disabling controls which cannot
	// affect the in-process renderer.
	m_rendererNominalRangeCombo.EnableWindow(directShowSelected);
	m_rendererTransferFunctionCombo.EnableWindow(directShowSelected);
	m_rendererTransferMatrixCombo.EnableWindow(directShowSelected);
	m_rendererPrimariesCombo.EnableWindow(directShowSelected);
	if (CWnd* group = GetDlgItem(IDC_STATIC_RENDERER_DIRECTSHOW_GROUP))
		group->EnableWindow(directShowSelected);

	const UINT directShowLabels[] = {
		IDC_STATIC_RENDERER_NOMINAL_RANGE_LABEL,
		IDC_STATIC_RENDERER_TRANSFER_FUNCTION_LABEL,
		IDC_STATIC_RENDERER_TRANSFER_MATRIX_LABEL,
		IDC_STATIC_RENDERER_PRIMARIES_LABEL
	};
	for (const UINT controlId : directShowLabels)
	{
		if (CWnd* label = GetDlgItem(controlId))
			label->EnableWindow(directShowSelected);
	}

	UpdateTimingClockFrameOffsetAvailability();
}


void CVideoProcessorDlg::OnBnClickedRendererVideoFrameUseQueueCheck()
{
	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnBnClickedRendererVideoFrameUseQueueCheck()")));

	const bool useQueue = m_rendererVideoFrameUseQeueueCheck.GetCheck();

	m_wantToRestartRenderer = true;
	UpdateState();
}


void CVideoProcessorDlg::OnRendererSceneCorrectionModeSelected()
{
	if (!IsAlphaRendererSelected() && !IsP010VideoConversionSelected())
		return;

	const int selection = m_rendererSceneCorrectionModeCombo.GetCurSel();
	m_sceneAwareTimingCorrection = selection != 0;
	if (m_videoRenderer)
	{
		// VP selects a separate renderer at construction. DirectShow changes
		// its presentation timestamp generator and must start on
		// a fresh DirectShow segment instead of switching timestamp domains while
		// madVR still owns queued samples from the previous cadence.
		OnBnClickedRendererRestart();
	}
}


void CVideoProcessorDlg::OnBnClickedRendererReset()
{
	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnBnClickedRendererReset()")));
	
	DebugLog::Log("UI: OnBnClickedRendererReset() - button clicked");

	if (!m_videoRenderer)
	{
		DebugLog::Log("UI: OnBnClickedRendererReset() - ERROR: m_videoRenderer is null!");
		return;
	}
	
	DebugLog::Log("UI: OnBnClickedRendererReset() - calling m_videoRenderer->Reset()");

	RequestRendererReset(RendererResetReason::Manual, true, 0,
		RendererResetOrigin::UserManual);
	
	DebugLog::Log("UI: OnBnClickedRendererReset() - Reset() returned");
}


void CVideoProcessorDlg::OnBnClickedRendererResetAutoCheck()
{
	const bool checked = m_rendererResetAutoCheck.GetCheck();
	DEBUGLOG("Queue pressure auto-reset %s",
		checked ? "enabled" : "disabled");
	if (!checked)
		m_consecutiveFullSeconds = 0;
}


void CVideoProcessorDlg::OnRendererDirectShowStartStopTimeMethodSelected()
{
	UpdateTimingClockFrameOffsetAvailability();
	OnBnClickedRendererRestart();
}


void CVideoProcessorDlg::OnRendererDirectShowNominalRangeSelected()
{
	OnBnClickedRendererRestart();
}


void CVideoProcessorDlg::OnRendererDirectShowTransferFunctionSelected()
{
	OnBnClickedRendererRestart();
}


void CVideoProcessorDlg::OnRendererDirectShowTransferMatrixSelected()
{
	OnBnClickedRendererRestart();
}


void CVideoProcessorDlg::OnRendererDirectShowPrimariesSelected()
{
	OnBnClickedRendererRestart();
}


void CVideoProcessorDlg::OnBnClickedRendererFullScreenCheck()
{
	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnBnClickedRendererFullScreenCheck()")));
	if (m_rendererFullscreenCheck.GetCheck())
	{
		m_fullscreenEntryTransitionPending = true;
		DebugLog::Log(
			"Transition reset detected: trigger=fullscreen-entry "
			"state=awaiting-renderer-boundary delay=%d seconds "
			"action=existing-auto-reset-before-post-stall-telemetry",
			m_queueResetDelaySeconds);
	}
	else
	{
		m_fullscreenEntryTransitionPending = false;
		KillTimer(FULLSCREEN_ACTIVATION_TIMER_ID);
		m_fullscreenActivation.Cancel();
	}
	if (m_rendererFullscreenCheck.GetCheck())
	{
		m_fullscreenActivation.Arm(GetTickCount64());
		ScheduleFullscreenActivation();
	}

	if (m_fullscreenRetargetPending)
	{
		// Keyboard/API commands can still change the checkbox while the UI
		// control is disabled. Do not interrupt madVR's active graph retarget;
		// the frame-ready boundary consumes this final intent below.
		const bool desiredFullscreen =
			m_rendererFullscreenCheck.GetCheck() != FALSE;
		const bool requiresCoveredRebuild =
			FullscreenRetargetRequiresCoveredRebuild(
				m_fullscreenRetargetExiting, desiredFullscreen);
		DebugLog::Log(
			"Fullscreen retarget intent coalesced: active_direction=%s "
			"desired_fullscreen=%d action=%s",
			m_fullscreenRetargetExiting ? "exit" : "enter",
			desiredFullscreen ? 1 : 0,
			requiresCoveredRebuild ?
				"defer-covered-rebuild" : "continue-active-retarget");
		return;
	}

	if (TryStartFullscreenRetarget())
		return;
	if (!m_rendererFullscreenCheck.GetCheck() && !m_fullScreenVideoWindow)
		videoProcessorApp.RestoreDisplayTopology("fullscreen-off");
	if (m_videoRenderer && !m_activeRendererIsDirectShow)
	{
		// Alpha reconstructs its own swapchain for an HWND/fullscreen change.
		// Coalesce rapid toggles into the final renderer start. The replacement
		// owns a fresh queue, so the host boundary is diagnostic rather than a
		// reason for a second delayed queue generation.
		m_alphaHostTransitionPending = true;
		DebugLog::Log(
			"Alpha fullscreen host transition requested: state=fresh-start-pending");
	}

	m_postRendererStartRequiresGraph = true;
	m_wantToRestartRenderer = true;
	UpdateState();
}

void CVideoProcessorDlg::OnCbnSelchangeFullscreenmodeCombo()
{
	int p = m_fullScreenModeCombo.GetCurSel();
	if (p == 0)
		m_windowedFullScreenMode = false;
	if (p == 1)
		m_windowedFullScreenMode = true;

	if (m_fullScreenVideoWindow)
	{
		if (m_videoRenderer && !m_activeRendererIsDirectShow)
		{
			m_alphaHostTransitionPending = true;
			DebugLog::Log(
				"Alpha fullscreen presentation-mode transition requested: "
				"state=fresh-start-pending");
		}
		// The current or pending DirectShow graph can still own this HWND.
		// Recreate it only after renderer teardown has reached a terminal point.
		m_fullscreenModeChangePending = true;
		m_postRendererStartRequiresGraph = true;
		m_wantToRestartRenderer = true;
		UpdateState();
	}

}

//
// Custom message handlers
//


LRESULT CVideoProcessorDlg::OnMessageCaptureDeviceFound(WPARAM wParam, LPARAM lParam)
{
	ACaptureDeviceComPtr captureDevice;
	captureDevice.Attach((ACaptureDevice*)wParam);

	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnMessageCaptureDeviceFound(): %s"), captureDevice->GetName()));

	m_captureDevices.insert(captureDevice);

	RefreshCaptureDeviceList();

	return 0;
}


LRESULT	CVideoProcessorDlg::OnMessageCaptureDeviceLost(WPARAM wParam, LPARAM lParam)
{
	ACaptureDeviceComPtr captureDevice;
	captureDevice.Attach((ACaptureDevice*)wParam);

	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnMessageCaptureDeviceLost(): %s"), captureDevice->GetName()));

	auto it = m_captureDevices.find(captureDevice);
	if (it == m_captureDevices.end())
		FatalError(TEXT("Cannot find capture device to remove"));

	// Device being removed is the one we're using, let's stop using it
	if (m_captureDevice == captureDevice)
	{
		m_desiredCaptureDevice = nullptr;
		UpdateState();
	}

	m_captureDevices.erase(it);

	RefreshCaptureDeviceList();

	return 0;
}


LRESULT	CVideoProcessorDlg::OnMessageCaptureDeviceStateChange(WPARAM wParam, LPARAM lParam)
{
	const CaptureDeviceState newState = (CaptureDeviceState)wParam;

	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnMessageCaptureDeviceStateChange(): %s->%s"),
		ToString(m_captureDeviceState), ToString(newState)));

	if (!m_captureDevice)
		return 0;

	assert(newState != m_captureDeviceState);
	m_captureDeviceState = newState;
	m_cadenceIntervalEstimate.Reset();

	bool enableButtons = false;

	switch (newState)
	{
	case CaptureDeviceState::CAPTUREDEVICESTATE_READY:
		m_captureDeviceStateText.SetWindowText(TEXT("Ready"));
		break;

	case CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING:
		m_captureDeviceStateText.SetWindowText(TEXT("Capturing"));
		m_timingClockDescriptionText.SetWindowText(m_captureDevice->GetTimingClock()->TimingClockDescription());
		enableButtons = true;
		break;

	default:
		assert(false);
	}

	m_captureDeviceRestartButton.EnableWindow(enableButtons);

	UpdateState();

	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnMessageCaptureDeviceStateChange(): Done")));
	return 0;
}


LRESULT CVideoProcessorDlg::OnMessageCaptureDeviceCardStateChange(WPARAM wParam, LPARAM lParam)
{
	CaptureDeviceCardStateComPtr cardState;
	cardState.Attach((CaptureDeviceCardState*)wParam);
	assert(cardState);

	DbgLog((LOG_TRACE, 1,
		TEXT("CVideoProcessorDlg::OnMessageCaptureDeviceCardStateChange(): Locked=%s, DisplayMode=%s"),
		ToString(cardState->inputLocked),
		cardState->inputDisplayMode ? cardState->inputDisplayMode->ToString() : TEXT("")
		));

	if (cardState->inputLocked == InputLocked::NO)
		m_osdPlaybackSession.Restart();
	m_cadenceInputLocked = cardState->inputLocked;
	if (cardState->inputLocked != InputLocked::YES)
	{
		m_cadenceIntervalEstimate.Reset();
		m_processCpuUsage.Reset();
		m_loggedCpuPeakPercent = 0.0;
	}

	// Input fields
	m_inputLockedText.SetWindowText(ToString(cardState->inputLocked));

	if (cardState->inputDisplayMode)
		m_inputDisplayModeText.SetWindowText(cardState->inputDisplayMode->ToString());
	else
		m_inputDisplayModeText.SetWindowText(TEXT(""));

	if (cardState->inputEncoding != ColorFormat::UNKNOWN)
		m_inputEncodingText.SetWindowText(ToString(cardState->inputEncoding));
	else
		m_inputEncodingText.SetWindowText(TEXT(""));

	if (cardState->inputBitDepth != BitDepth::UNKNOWN)
		m_inputBitDepthText.SetWindowText(ToString(cardState->inputBitDepth));
	else
		m_inputBitDepthText.SetWindowText(TEXT(""));

	// Other
	m_captureDeviceOtherList.ResetContent();
	for (auto& str : cardState->other)
	{
		m_captureDeviceOtherList.AddString(str);
	}

	UpdateState();

	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnMessageCaptureDeviceCardStateChange(): Done")));
	return 0;
}

LRESULT CVideoProcessorDlg::OnMessageCaptureDeviceVideoStateChange(WPARAM wParam, LPARAM lParam)
{
	std::unique_ptr<CaptureVideoStateNotification> notification(
		reinterpret_cast<CaptureVideoStateNotification*>(wParam));
	if (!notification || !notification->state)
		return 0;
	VideoStateComPtr videoState = notification->state;
	const uint64_t captureEpoch = notification->captureEpoch;
	const uint64_t notificationSequence = notification->sequence;
	const uint64_t handlerLatencyUs = static_cast<uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(
			std::chrono::steady_clock::now() -
			notification->publicationTime).count());
	{
		std::lock_guard<std::mutex> sourceLock(
			m_captureVideoStateNotificationMutex);
		if (!m_captureDevice ||
			notification->source.p != m_captureVideoStateSource ||
			captureEpoch != m_captureVideoStateSourceEpoch)
		{
			DebugLog::Log(
				"Capture video-state notification ignored for stale "
				"capture run: sequence=%llu epoch=%llu source=%p "
				"current_epoch=%llu current_source=%p",
				static_cast<unsigned long long>(notificationSequence),
				static_cast<unsigned long long>(captureEpoch),
				notification->source.p,
				static_cast<unsigned long long>(
					m_captureVideoStateSourceEpoch),
				m_captureVideoStateSource);
			return 0;
		}
	}
	if (!notification->source.IsEqualObject(m_captureDevice))
	{
		DebugLog::Log(
			"Capture video-state notification ignored for stale device: "
			"sequence=%llu source=%p current=%p",
			static_cast<unsigned long long>(notificationSequence),
			notification->source.p, m_captureDevice.p);
		return 0;
	}
	const uint64_t latestNotificationSequence =
		m_rendererIngressState->LatestCaptureSequence();
	if (notificationSequence != latestNotificationSequence)
	{
		DebugLog::Log(
			"Capture video-state notification superseded before UI handling: "
			"sequence=%llu latest=%llu valid=%d change_class=%s "
			"handler_latency_us=%llu action=ignore",
			static_cast<unsigned long long>(notificationSequence),
			static_cast<unsigned long long>(latestNotificationSequence),
			videoState->valid ? 1 : 0,
			ToString(notification->changeClass),
			static_cast<unsigned long long>(handlerLatencyUs));
		return 0;
	}
	m_appliedCaptureVideoStateNotificationSequence =
		notificationSequence;

	// A valid notification resolves any previously deferred invalid state before
	// it can stop the renderer.  DeckLink can transiently publish UNKNOWN video
	// state while its live samples continue, notably after a profile refresh.
	if (videoState->valid && m_deferredInvalidCaptureVideoState)
	{
		KillTimer(TRANSIENT_INVALID_VIDEO_STATE_TIMER_ID);
		m_deferredInvalidCaptureVideoState.Release();
		m_invalidCaptureStateGrace.Reset();
		DebugLog::Log(
			"Transient invalid capture video state cleared by valid notification: "
			"sequence=%llu",
			static_cast<unsigned long long>(notificationSequence));
	}

	// Bounded mode keeps the first deadline; legacy mode preserves the old
	// behavior of restarting the grace on each invalid notification.
	if (!videoState->valid &&
		m_videoRenderer &&
		m_rendererState == RendererState::RENDERSTATE_RENDERING &&
		m_captureDeviceVideoState &&
		m_captureDeviceVideoState->valid)
	{
		const ULONGLONG now = GetTickCount64();
		m_invalidCaptureStateGrace.ObserveInvalid(now,
			m_captureDevice ? m_captureDevice->VideoFrameCapturedCount() : 0);
		const uint64_t remainingMs = m_invalidCaptureStateGrace.RemainingMs(now);
		if (remainingMs > 0)
		{
			m_deferredInvalidCaptureVideoState = videoState;
			SetTimer(TRANSIENT_INVALID_VIDEO_STATE_TIMER_ID,
				static_cast<UINT>(remainingMs), nullptr);
			DebugLog::Log(
				"Transient invalid capture video state deferred: sequence=%llu "
				"remaining_ms=%llu action=retain-last-valid-state-until-deadline",
				static_cast<unsigned long long>(notificationSequence),
				static_cast<unsigned long long>(remainingMs));
			return 0;
		}
		DebugLog::Log(
			"Transient invalid capture video state persisted through grace; "
			"source=notification action=apply-invalid-state");
	}

	// The ordinary state path now owns this notification (including expiry
	// before the timer runs). No stale timer may overwrite a subsequent state.
	KillTimer(TRANSIENT_INVALID_VIDEO_STATE_TIMER_ID);
	m_deferredInvalidCaptureVideoState.Release();
	m_invalidCaptureStateGrace.Reset();

	DbgLog((LOG_TRACE, 1,
		TEXT("CVideoProcessorDlg::OnMessageCaptureDeviceVideoStateChange(): Valid=%s"),
		videoState->valid ? TEXT("Yes") : TEXT("No")));

	assert(videoState);
	assert(m_captureDevice);
	const CaptureVideoStateChangeClass appliedChangeClass =
		ClassifyCaptureVideoStateChange(
			m_captureDeviceVideoState,
			*videoState);
	const bool metadataOnlyUpdate = appliedChangeClass ==
		CaptureVideoStateChangeClass::StaticHdrMetadataOnly;
	const VideoStateComPtr previousCaptureVideoState =
		m_captureDeviceVideoState;

	const bool wasNewLldvEffective =
		m_useNewLldvHeuristic &&
		m_newLldvCandidateConfirmed &&
		IsNewLldvModeSelected();

	m_captureDeviceVideoState = videoState;
	const bool newLldvJustConfirmed = UpdateNewLldvCandidate();
	const bool newLldvWasCleared =
		wasNewLldvEffective && !m_newLldvCandidateConfirmed;
	const bool newLldvJustEndedInSdr =
		newLldvWasCleared && videoState->valid && videoState->eotf == EOTF::SDR;
	const bool promotionRestartWasPending =
		newLldvWasCleared &&
		(m_lldvRestartPending || m_lldvChangeRestartDelaySeconds >= 0);

	// A source can return to its menu while the delayed promotion restart is
	// still pending.  Do not let that stale timer rebuild the graph as PQ after
	// the candidate has already disappeared.
	if (newLldvWasCleared)
	{
		KillTimer(LLDV_CHANGE_RESTART_TIMER_ID);
		m_lldvChangeRestartDelaySeconds = -1;
		m_lldvRestartPending = false;

		if (promotionRestartWasPending)
		{
			DebugLog::Log(
				"New LLDV promotion cancelled: candidate ended before renderer restart");
		}
	}

	// Static HDR metadata is not part of the live-video cadence contract. Some
	// sources briefly withdraw and re-publish that block while format, EOTF, and
	// colorspace remain unchanged. Retain timing evidence for those updates.
	if (metadataOnlyUpdate)
	{
		if (DebugLog::IsEnhancedLoggingEnabled())
		{
			DebugLog::Log(
				"Capture video state metadata-only update: raw_eotf=%s "
				"raw_colorspace=%s hdr_previous=%d hdr_current=%d "
				"source_change_class=%s applied_change_class=%s ingress=%s "
				"action=retain-cadence-tracking",
				CStringA(ToString(videoState->eotf)).GetString(),
				CStringA(ToString(videoState->colorspace)).GetString(),
				previousCaptureVideoState->hdrData ? 1 : 0,
				videoState->hdrData ? 1 : 0,
				ToString(notification->changeClass),
				ToString(appliedChangeClass),
				notification->retainedRendererIngress ? "retained" : "gated");
		}
	}
	else if (appliedChangeClass != CaptureVideoStateChangeClass::Duplicate)
	{
		// Reset refresh-rate tracking on a material signal-contract change to
		// prevent false-positive detection.
		m_lastKnownRefreshRate = 0.0;
		m_cadenceIntervalEstimate.Reset();
		m_processCpuUsage.Reset();
		m_loggedCpuPeakPercent = 0.0;
		m_resyncPendingResetSeconds = -1;
		DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnMessageCaptureDeviceVideoStateChange(): Reset refresh rate tracking")));
	}

	ObserveEotfTransition(videoState->eotf, videoState->valid,
		"capture-state");

	const bool rendererAcceptedState = BuildPushVideoState();
	if (rendererAcceptedState &&
		videoState->valid &&
		m_videoRenderer &&
		m_rendererState == RendererState::RENDERSTATE_RENDERING)
	{
		m_rendererCaptureVideoStateNotificationSequence =
			notificationSequence;
		const bool currentAcknowledged =
			m_rendererIngressState->AcknowledgeCaptureSequence(
				notificationSequence);
		if (DebugLog::IsEnhancedLoggingEnabled())
		{
			const RendererIngressState::CaptureSequenceSnapshot ingress =
				m_rendererIngressState->CaptureSequences();
			DebugLog::Log(
				"Capture video-state acknowledgement: sequence=%llu "
				"source_change_class=%s applied_change_class=%s ingress=%s "
				"handler_latency_us=%llu current=%d published=%llu "
				"required=%llu acknowledged=%llu",
				static_cast<unsigned long long>(notificationSequence),
				ToString(notification->changeClass),
				ToString(appliedChangeClass),
				notification->retainedRendererIngress ? "retained" : "gated",
				static_cast<unsigned long long>(handlerLatencyUs),
				currentAcknowledged ? 1 : 0,
				static_cast<unsigned long long>(ingress.published),
				static_cast<unsigned long long>(ingress.required),
				static_cast<unsigned long long>(ingress.acknowledged));
		}
	}

	// If the renderer did not accept the new state we need to restart the renderer
	if (!rendererAcceptedState)
	{
		if (!videoState->valid)
		{
			// UpdateState() stops the graph for an invalid signal.  Do not leave a
			// restart request behind for when capture becomes valid again.
			DbgLog((LOG_TRACE, 1,
				TEXT("Renderer rejected invalid video state; existing invalid-signal stop path will handle it")));
			DebugLog::Log(
				"Renderer video-state update rejected: signal invalid; action=stop renderer");
		}
		else if (newLldvJustConfirmed && IsNewLldvModeSelected())
		{
			// BT.2020/SDR LLDV changes the effective output to PQ while the raw
			// DeckLink EOTF remains SDR.  Use the stabilized LLDV restart path.
			ScheduleNewLldvRendererRestart();
		}
		else if (newLldvJustEndedInSdr)
		{
			if (promotionRestartWasPending)
			{
				DbgLog((LOG_TRACE, 1,
					TEXT("New LLDV heuristic: promotion cancelled; restarting renderer for rejected menu state")));
				DebugLog::Log(
					"New LLDV exit: promotion cancelled before PQ graph restart; raw state %s / %s; restarting renderer for rejected menu state",
					CStringA(ToString(videoState->eotf)).GetString(),
					CStringA(ToString(videoState->colorspace)).GetString());
			}
			else
			{
				DbgLog((LOG_TRACE, 1,
					TEXT("New LLDV heuristic: effective PQ ended; restarting renderer to clear HDR state")));
				DebugLog::Log(
					"New LLDV exit: effective PQ -> SDR, raw state %s / %s; restarting renderer to clear madVR HDR state",
					CStringA(ToString(videoState->eotf)).GetString(),
					CStringA(ToString(videoState->colorspace)).GetString());
			}
			m_wantToRestartRenderer = true;
		}
		else if (m_lldvRestartPending || m_lldvChangeRestartDelaySeconds >= 0)
		{
			// Additional state notifications must not bypass the stabilized LLDV
			// promotion path while its restart is already queued.
			DbgLog((LOG_TRACE, 1,
				TEXT("Renderer rejected pending LLDV PQ state; keeping scheduled promotion restart")));
			DebugLog::Log(
				"Renderer video-state update rejected during pending LLDV promotion; action=keep scheduled PQ restart");
		}
		else if (m_eotfTransition.HasPendingCandidate())
		{
			// The raw EOTF path has already scheduled its stabilization restart.
			// Preserve that delay instead of performing a second immediate restart.
			DbgLog((LOG_TRACE, 1,
				TEXT("Renderer rejected video state during raw EOTF transition; using pending stabilization restart")));
			DebugLog::Log(
				"Renderer video-state update rejected during raw EOTF transition; action=deferred stabilization restart");
		}
		else
		{
			DbgLog((LOG_TRACE, 1,
				TEXT("Capture video state update was rejected by renderer; restarting renderer")));
			DebugLog::Log(
				"Renderer rejected capture video state update; action=restart renderer");
			m_wantToRestartRenderer = true;
		}
	}
	// Note: Automatic reset for signal changes is now handled at the lower level
	// by CBufferedLiveSourceVideoOutputPin detecting frame counter changes

	// New round, new chances, reset state here
	if (m_rendererState == RendererState::RENDERSTATE_FAILED &&
		!m_queueLaunchContractTerminalFailure)
	{
		m_rendererState = RendererState::RENDERSTATE_UNKNOWN;
	}

	if (!m_videoRenderer && videoState->valid)
	{
		if (!m_rendererStartEvaluationPosted)
		{
			m_rendererStartEvaluationPosted = true;
			if (!PostMessage(WM_MESSAGE_EVALUATE_RENDERER_START, 0, 0))
			{
				m_rendererStartEvaluationPosted = false;
				DebugLog::Log(
					"Capture video-state start evaluation post failed: "
					"sequence=%llu",
					static_cast<unsigned long long>(
						notificationSequence));
				UpdateState();
			}
		}
	}
	else
	{
		UpdateState();
	}

	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnMessageCaptureDeviceVideoStateChange(): Done")));
	return 0;
}


LRESULT CVideoProcessorDlg::OnMessageEvaluateRendererStart(
	WPARAM,
	LPARAM)
{
	m_rendererStartEvaluationPosted = false;
	const uint64_t latestNotificationSequence =
		m_rendererIngressState->LatestCaptureSequence();
	if (m_appliedCaptureVideoStateNotificationSequence !=
		latestNotificationSequence)
	{
		DebugLog::Log(
			"Renderer start evaluation superseded: applied_sequence=%llu "
			"latest_sequence=%llu action=wait-for-latest-state",
			static_cast<unsigned long long>(
				m_appliedCaptureVideoStateNotificationSequence),
			static_cast<unsigned long long>(
				latestNotificationSequence));
		return 0;
	}
	UpdateState();
	return 0;
}



LRESULT CVideoProcessorDlg::OnMessageCaptureDeviceError(WPARAM wParam, LPARAM lParam)
{
	CString error(*(CString*)wParam);
	delete (CString*)wParam;

	DebugLog::Log("Capture error: %s", CStringA(error).GetString());
	::MessageBox(nullptr, error, TEXT("Capture error"), MB_OK | MB_ICONERROR | MB_SYSTEMMODAL);

	return 0;
}
LRESULT CVideoProcessorDlg::OnMessageDirectShowNotification(WPARAM wParam, LPARAM lParam)
{
	const uint32_t messageGeneration = static_cast<uint32_t>(lParam);
	const uint32_t currentGeneration =
		m_rendererGeneration.load(std::memory_order_acquire);
	const std::shared_ptr<IVideoRenderer> renderer =
		std::atomic_load_explicit(
			&m_videoRenderer, std::memory_order_acquire);
	if (!RendererGenerationGate::Accept(
		messageGeneration, currentGeneration, renderer != nullptr) ||
		!m_activeRendererIsDirectShow)
	{
		DebugLog::Log(
			"DirectShow notification rejected: message_generation=%u "
			"current_generation=%u renderer=%d directshow=%d",
			messageGeneration, currentGeneration, renderer ? 1 : 0,
			m_activeRendererIsDirectShow ? 1 : 0);
		return 0;
	}

	const HRESULT hr = renderer->OnWindowsEvent(wParam, lParam);
	if (FAILED(hr))
		FatalError(TEXT("Failed to handle windows event in renderer"));

	return 0;
}


LRESULT CVideoProcessorDlg::OnMessageDirectShowOwnerCompletion(
	WPARAM wParam, LPARAM lParam)
{
	const uint32_t messageGeneration = static_cast<uint32_t>(lParam);
	const uint32_t currentGeneration =
		m_rendererGeneration.load(std::memory_order_acquire);
	const std::shared_ptr<IVideoRenderer> renderer =
		std::atomic_load_explicit(
			&m_videoRenderer, std::memory_order_acquire);
	if (!RendererGenerationGate::Accept(
		messageGeneration, currentGeneration, renderer != nullptr) ||
		!m_activeRendererIsDirectShow)
	{
		DebugLog::Log(
			"DirectShow owner completion rejected: message_generation=%u "
			"current_generation=%u renderer=%d directshow=%d",
			messageGeneration, currentGeneration, renderer ? 1 : 0,
			m_activeRendererIsDirectShow ? 1 : 0);
		return 0;
	}

	const HRESULT hr = renderer->OnOwnerCompletionWake(wParam, lParam);
	if (FAILED(hr))
		FatalError(TEXT("Failed to handle DirectShow owner completion"));
	DebugLog::Log(
		"Renderer handoff audit: phase=owner-completion-accepted "
		"generation=%u renderer=%S target=%p fullscreen_host=%p",
		messageGeneration, static_cast<LPCTSTR>(m_activeRendererName),
		m_rendererTargetHwnd,
		m_fullScreenVideoWindow ? m_fullScreenVideoWindow->GetHWND() : nullptr);
	return 0;
}


LRESULT CVideoProcessorDlg::OnMessageRendererStateChange(WPARAM wParam, LPARAM lParam)
{
	const RendererState newRendererState = (RendererState)wParam;
	const uint32_t messageGeneration = static_cast<uint32_t>(lParam);
	const uint32_t currentGeneration =
		m_rendererGeneration.load(std::memory_order_acquire);
	if (!RendererGenerationGate::Accept(
		messageGeneration, currentGeneration, m_videoRenderer != nullptr))
	{
		DebugLog::Log(
			"Renderer state rejected: state=%d message_generation=%u "
			"current_generation=%u renderer=%d",
			static_cast<int>(newRendererState), messageGeneration,
			currentGeneration, m_videoRenderer ? 1 : 0);
		return 0;
	}

	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnMessageRendererStateChange(): %s->%s"),
		ToString(m_rendererState), ToString(newRendererState)));

	if (m_rendererState == RendererState::RENDERSTATE_STOPPING && newRendererState == RendererState::RENDERSTATE_READY)
	{
		int a = 1;
	}


	assert(m_videoRenderer);

	bool enableButtons = false;

	assert(newRendererState != RendererState::RENDERSTATE_UNKNOWN);
	assert(m_rendererState != newRendererState);
	const RendererState oldRendererState = m_rendererState;
	m_rendererState = newRendererState;
	if (newRendererState == RendererState::RENDERSTATE_STOPPED ||
		newRendererState == RendererState::RENDERSTATE_FAILED)
	{
		m_osdAcceptedInputColor.Reset();
		m_profileRuntime.ResetSourceAspect();
	}

	switch (newRendererState)
	{
	// Renderer ready, can be started if wanted
	case RendererState::RENDERSTATE_READY:

		
		assert(oldRendererState == RendererState::RENDERSTATE_STARTING);

		m_restartQueuedBecauseEotf = false;

        WindowsDisplayDiagnostics::Log(m_rendererTargetHwnd, "host-ready", m_activeRendererName.GetString(), this);
		m_rendererStateText.SetWindowText(TEXT("Ready"));
		if (m_profileRuntime.IsInitialized())
		{
			const auto snapshot = m_profileRuntime.GetSnapshot();
			PublishUnifiedProfileEvent("renderer.ready", "renderer_ready",
				nullptr, snapshot);
		}
		break;

	// Renderer running, ready for frames
	case RendererState::RENDERSTATE_RENDERING:
	{


		assert(oldRendererState == RendererState::RENDERSTATE_READY);

		m_restartQueuedBecauseEotf = false;
		const uint64_t latestCaptureSequence =
			m_rendererIngressState->LatestCaptureSequence();
		if (m_rendererCaptureVideoStateNotificationSequence == 0 ||
			m_rendererCaptureVideoStateNotificationSequence !=
				latestCaptureSequence ||
			m_rendererCaptureVideoStateNotificationSequence !=
				m_appliedCaptureVideoStateNotificationSequence)
		{
			DebugLog::Log(
				"Renderer reached running with superseded capture state: "
				"renderer_sequence=%llu applied_sequence=%llu "
				"latest_sequence=%llu action=covered-retire",
				static_cast<unsigned long long>(
					m_rendererCaptureVideoStateNotificationSequence),
				static_cast<unsigned long long>(
					m_appliedCaptureVideoStateNotificationSequence),
				static_cast<unsigned long long>(
					latestCaptureSequence));
			m_postRendererStartRequiresGraph = true;
			m_wantToRestartRenderer = true;
			break;
		}
		EvaluateDirectShowQueueLaunchContract("renderer-rendering");
		if (m_queueLaunchContractTerminalFailure || m_wantToRestartRenderer)
			break;
		m_acceptedRendererName = m_activeRendererName;
		DebugLog::Log(
			"Renderer accepted for configuration fallback: renderer=%S generation=%u",
			m_acceptedRendererName.GetString(),
			m_rendererGeneration.load(std::memory_order_acquire));
		// A fresh renderer establishes the only baseline used by event and
		// periodic EOTF observations.
		if (m_captureDeviceVideoState && m_captureDeviceVideoState->valid)
		{
			m_eotfTransition.Reset(m_captureDeviceVideoState->eotf);
			DebugLog::Log("EOTF transition baseline: active=%s source=renderer-start",
				CStringA(ToString(m_captureDeviceVideoState->eotf)).GetString());
		}
		else
		{
			m_eotfTransition.Reset(EOTF::UNKNOWN);
		}

		if (m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING &&
			m_captureDevice)
		{
			m_rendererStartCapturedFrameCount =
				m_captureDevice->VideoFrameCapturedCount();
			m_rendererFrameBaselineValid = true;
			DbgLog((LOG_TRACE, 1,
				TEXT("OSD VFrames: renderer-start baseline set to %llu captured frames"),
				m_rendererStartCapturedFrameCount));
		}
		else
		{
			m_rendererStartCapturedFrameCount = 0;
			m_rendererFrameBaselineValid = false;
		}
		m_refillVerification = {};
		m_refillCorrection = 0;
		m_fullscreenSettleRequest = 0;
		m_fullscreenChecks = {};
		m_osdPlaybackSession.Restart();
		ResumeRendererIngress();
		enableButtons = true;
		m_rendererTransitionWindow.KeepOnTop();
		m_rendererStateText.SetWindowText(TEXT("Rendering"));
		ApplyStatsOverlayForActiveRenderer();
		UpdateProfileChangeOverlay(GetTickCount64());
		m_rendererStartTime = GetTickCount();
		const bool settlingDisplayTransition =
			m_displayTransitionAwaitingRenderer;
		m_displayTransitionAwaitingRenderer = false;
		const UINT windowSettleDelayMs =
			settlingDisplayTransition ? 2000 : 0;
		m_queueResetIgnoreEventsUntil =
			GetTickCount64() + windowSettleDelayMs + 10000;
		g_displayRefreshRateSampler->ResetMeasurement();
		// A newly constructed Alpha queue/swapchain is already clean and can
		// reveal on its first verified submit. DirectShow retains the proven
		// stop/reset/run re-prime after its full configured settling delay.
		const bool postStartRequiresGraph =
			m_postRendererStartRequiresGraph;
		m_postRendererStartRequiresGraph = true;
		const bool fullscreenEntryTransition =
			m_fullscreenEntryTransitionPending;
		const bool rendererSwitchTransition =
			m_rendererSwitchTransitionPending;
		m_fullscreenEntryTransitionPending = false;
		m_rendererSwitchTransitionPending = false;
		if (RendererGenerationGate::ConsumePostSwapRuleReapply(
			m_rendererSwitchProfileReapplyGeneration,
			messageGeneration, currentGeneration,
			m_videoRenderer != nullptr,
			m_rendererState == RendererState::RENDERSTATE_RENDERING))
		{
			DebugLog::Log(
				"Post-swap profile rules reapply: renderer=%S generation=%u "
				"state=running action=reapply-rules",
				m_activeRendererName.GetString(), messageGeneration);
			OnCommandReapplyRules();
			if (m_rendererState != RendererState::RENDERSTATE_RENDERING ||
				m_wantToRestartRenderer)
			{
				DebugLog::Log(
					"Post-swap profile rules reapply: renderer=%S generation=%u "
					"outcome=successor-restart-requested",
					m_activeRendererName.GetString(), messageGeneration);
				break;
			}
		}
		if (m_activeRendererIsDirectShow)
		{
			if (fullscreenEntryTransition || rendererSwitchTransition)
			{
				const RendererResetReason transitionReason =
					fullscreenEntryTransition ?
						RendererResetReason::HostTransition :
						RendererResetReason::RendererSwitch;
				const UINT delayMs = static_cast<UINT>(
					m_queueResetDelaySeconds * 1000);
				const RendererResetCoordinator::SubmissionReceipt resetReceipt =
					RequestRendererReset(transitionReason, true, delayMs);
				const bool resetAccepted = resetReceipt.accepted;
				if (resetAccepted)
				{
					m_videoRenderer->SetPostStallResetTelemetrySuppressedUntil(
						GetTickCount64() + delayMs +
							PostStallResetAdvisor::QUIET_WINDOW_MS);
				}
				DebugLog::Log(
					"Transition reset armed: renderer=%S backend=DirectShow "
					"trigger=%s delay=%ums scope=graph request=%s "
					"action=existing-auto-reset-before-post-stall-telemetry",
					static_cast<LPCTSTR>(m_activeRendererName),
					fullscreenEntryTransition ? "fullscreen-entry" :
						"renderer-switch",
					delayMs, resetAccepted ? "accepted" : "covered-or-rejected");
			}
			else
			{
				// DirectShow starts provisionally, then uses validated DXGI vblank
				// evidence to make one serialized graph reset and exact VP prefill.
				DebugLog::Log(
					"Post-start reset deferred: renderer=%S backend=DirectShow "
					"legacy_requires_graph=%d display_settle=%u; "
					"awaiting output-readiness evidence",
					static_cast<LPCTSTR>(m_activeRendererName),
					postStartRequiresGraph ? 1 : 0, windowSettleDelayMs);
			}
		}
		else
		{
			const bool refreshTransition = m_alphaRefreshTransitionPending;
			const bool hostTransition = m_alphaHostTransitionPending;
			const bool backendHandoff = m_alphaBackendHandoffPending ||
				rendererSwitchTransition;
			const double previousRate = m_alphaRefreshTransitionPreviousRateHz;
			const double currentRate = m_alphaRefreshTransitionCurrentRateHz;
			m_alphaRefreshTransitionPending = false;
			m_alphaHostTransitionPending = false;
			m_alphaBackendHandoffPending = false;
			const AlphaFreshStartTransition freshStartTransition =
				refreshTransition ? AlphaFreshStartTransition::RefreshTransition :
				hostTransition ? AlphaFreshStartTransition::HostTransition :
				backendHandoff ? AlphaFreshStartTransition::BackendHandoff :
				AlphaFreshStartTransition::None;

			if (AlphaFreshStartRequiresDelayedReprime(freshStartTransition))
			{
				const RendererResetReason transitionReason =
					freshStartTransition ==
						AlphaFreshStartTransition::HostTransition ?
						RendererResetReason::HostTransition :
					freshStartTransition ==
						AlphaFreshStartTransition::BackendHandoff ?
						RendererResetReason::RendererSwitch :
						RendererResetReason::RefreshTransition;
				// The configured delay remains the fallback deadline. A standalone
				// fullscreen request can run earlier with measured queue evidence.
				const UINT delayMs = static_cast<UINT>(
					m_queueResetDelaySeconds * 1000);
				const RendererResetCoordinator::SubmissionReceipt resetReceipt =
					RequestRendererReset(
					transitionReason,
					false,
					delayMs);
				const bool resetAccepted = resetReceipt.accepted;
				// A completed refresh switch can also schedule this second,
				// queue-only reset. Never bypass the mode switch or graph work.
				const bool checkHost = transitionReason == RendererResetReason::HostTransition &&
					!settlingDisplayTransition;
				const bool checkRefresh = transitionReason == RendererResetReason::RefreshTransition &&
					currentRate > 0;
				if (resetAccepted && delayMs && (checkHost || checkRefresh) &&
					!backendHandoff && m_captureDevice &&
					m_fullScreenVideoWindow && m_rendererTargetHwnd == m_fullScreenVideoWindow->GetHWND())
				{
					m_fullscreenSettleRequest = resetReceipt.requestSequence;
					m_fullscreenSettleSignal = m_captureDevice->InputSignalGeneration();
					m_fullscreenSettleHz = checkRefresh ? currentRate : 0;
					if (resetReceipt.disposition == RendererResetCoordinator::SubmissionDisposition::Selected)
						m_fullscreenChecks.Arm(GetTickCount64(), resetReceipt.selectedDeadlineTick);
				}
				if (resetAccepted)
				{
					m_videoRenderer->SetPostStallResetTelemetrySuppressedUntil(
						GetTickCount64() + delayMs +
							PostStallResetAdvisor::QUIET_WINDOW_MS);
				}
				DebugLog::Log(
					"Transition reset armed: renderer=%S backend=VP trigger=%s "
					"previous=%.6fHz configured=%.6fHz delay=%d seconds request=%s "
					"scope=live-queue action=existing-auto-reset-before-post-stall-telemetry",
					static_cast<LPCTSTR>(m_activeRendererName),
					freshStartTransition ==
						AlphaFreshStartTransition::HostTransition ?
						"fullscreen-entry" :
					freshStartTransition ==
						AlphaFreshStartTransition::BackendHandoff ?
						"renderer-switch" : "refresh-transition",
					previousRate,
					currentRate,
					m_queueResetDelaySeconds,
					resetAccepted ? "accepted" : "covered-or-rejected");
			}
			else if (windowSettleDelayMs != 0)
			{
				// A real display-mode transition still needs its bounded hardware
				// settle interval even though the Alpha queue itself is fresh.
				const auto startReset = RequestRendererReset(
					RendererResetReason::PostRendererStart,
					false, windowSettleDelayMs);
				if (startReset.disposition == RendererResetCoordinator::SubmissionDisposition::Selected &&
					m_captureDevice && m_fullScreenVideoWindow &&
					m_rendererTargetHwnd == m_fullScreenVideoWindow->GetHWND()) {
					m_fullscreenSettleRequest = startReset.requestSequence;
					m_fullscreenSettleSignal = m_captureDevice->InputSignalGeneration();
					m_fullscreenSettleHz = 0;
				}
				DebugLog::Log(
					"Post-start reset retained: renderer=%S backend=Alpha "
					"reason=display-settle delay=%u",
					static_cast<LPCTSTR>(m_activeRendererName),
					windowSettleDelayMs);
			}
			else if (m_rendererResetTransitionActive)
			{
				// A replacement created inside an already-covered reset must still
				// acknowledge the rebound target and advance the transition model.
				// Its fresh queue needs no settling delay.
				RequestRendererReset(
					RendererResetReason::PostRendererStart,
					false, 0);
				DebugLog::Log(
					"Post-start reset retained: renderer=%S backend=Alpha "
					"reason=covered-transition-rebind delay=0",
					static_cast<LPCTSTR>(m_activeRendererName));
			}
			else
			{
				const char* transitionName =
					freshStartTransition == AlphaFreshStartTransition::HostTransition ?
						"host-transition" :
					freshStartTransition == AlphaFreshStartTransition::BackendHandoff ?
						"backend-handoff" : "routine-start";
				DebugLog::Log(
					"Post-start reset skipped: renderer=%S backend=Alpha "
					"reason=fresh-queue-and-swapchain transition=%s "
					"action=reveal-on-first-live-frame",
					static_cast<LPCTSTR>(m_activeRendererName),
					transitionName);
			}
		}
		if (m_rendererFullscreenCheck.GetCheck())
		{
			HWND renderWindow = m_rendererTargetHwnd;
			RECT rect = {};
			if (renderWindow)
				::GetWindowRect(renderWindow, &rect);
			DEBUGLOG(
				"Fullscreen host after renderer start hwnd=%p visible=%d "
				"rect=%ld,%ld-%ld,%ld display_settle_ms=%u",
				renderWindow, ::IsWindowVisible(renderWindow) ? 1 : 0,
				rect.left, rect.top, rect.right, rect.bottom,
				windowSettleDelayMs);
		}
		// LLDV can be confirmed while the graph is still starting. The
		// effective PQ state has already been rebuilt, but this graph accepted
		// the original SDR state, so restart once it is fully running.
		if (m_lldvRestartPending)
		{
			m_lldvRestartPending = false;
			m_wantToRestartRenderer = true;
			DbgLog((LOG_TRACE, 1,
				TEXT("LLDV confirmed during renderer startup - scheduling renderer restart")));
		}
		if (m_queueProfileResetRequest.pending &&
			!TryConsumeQueueProfileResetSatisfiedByFreshConstruction())
		{
			DebugLog::Log(
				"Queue profile reset: renderer=%S generation=%u "
				"action=dispatch-after-renderer-ready",
				m_activeRendererName.GetString(),
				m_rendererGeneration.load(std::memory_order_acquire));
			KillTimer(QUEUE_PROFILE_RESET_TIMER_ID);
			SetTimer(QUEUE_PROFILE_RESET_TIMER_ID, 1, nullptr);
		}
		break;
	}

	// Stopped rendering, can be cleaned up
	case RendererState::RENDERSTATE_STOPPED:

		
		assert(oldRendererState == RendererState::RENDERSTATE_STOPPING);

		m_restartQueuedBecauseEotf = false;

		RenderRemove();
		RenderGUIClear();
		m_rendererStateText.SetWindowText(TEXT(""));
		break;

	case RendererState::RENDERSTATE_FAILED:
		PauseRendererIngress();
		DestroyVideoRenderer();
		if (m_rendererRetirementPending)
		{
			// Keep the shield and host alive until the retirement worker has
			// finished the old renderer apartment.
		}
		else if (m_rendererResetTransitionActive)
			m_rendererState = RendererState::RENDERSTATE_UNKNOWN;
		else
		{
			m_rendererTransitionWindow.Hide();
			m_windowedVideoWindow.ShowLogo(true);
		}
		m_rendererStateText.SetWindowText(TEXT("Failed"));
		m_windowedVideoWindow.SetWindowText(
			TEXT("DirectShow renderer failed to build or start"));
		m_rendererFullscreenCheck.SetCheck(FALSE);
		enableButtons = !m_rendererResetTransitionActive;
		break;

	default:
		assert(false);
	}

	m_rendererRestartButton.EnableWindow(enableButtons);
	m_rendererResetButton.EnableWindow(enableButtons);

	UpdateState();

	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnMessageRendererStateChange(): Done")));
	return 0;
}


LRESULT CVideoProcessorDlg::OnMessageRendererLiveFrame(
	WPARAM wParam,
	LPARAM)
{
	TryRevealRendererTransition(static_cast<uint32_t>(wParam));
	TryClassifyActiveOutputSweepCase(GetTickCount64(), "live-frame-message");
	return 0;
}


LRESULT CVideoProcessorDlg::OnMessageRendererResetRequest(
	WPARAM,
	LPARAM)
{
	PumpRendererResetMailbox();
	return 0;
}


LRESULT CVideoProcessorDlg::OnMessageRendererRetired(
	WPARAM wParam,
	LPARAM)
{
	const uint64_t token = static_cast<uint64_t>(wParam);
	if (TryFinalizeRendererRetirement(token, "window-message"))
		UpdateState();
	return 0;
}


LRESULT CVideoProcessorDlg::OnMessageRendererIntentReady(
	WPARAM,
	LPARAM)
{
	if (!m_rendererConstructionActive)
		UpdateState();
	return 0;
}


bool CVideoProcessorDlg::TryFinalizeRendererRetirement(
	uint64_t token,
	const char* completionSource)
{
	if (!m_rendererRetirementPending ||
		token != m_rendererRetirementToken)
	{
		DebugLog::Log(
			"Renderer retirement completion ignored: token=%llu current=%llu pending=%d",
			static_cast<unsigned long long>(token),
			static_cast<unsigned long long>(m_rendererRetirementToken),
			m_rendererRetirementPending ? 1 : 0);
		return false;
	}
	RendererRetirementService::Completion completion;
	if (!m_rendererRetirementService.TryTakeCompletion(token, completion))
	{
		if (m_rendererRetirementWaitLoggedToken != token)
		{
			m_rendererRetirementWaitLoggedToken = token;
			DebugLog::Log(
				"Renderer retirement awaiting durable completion: "
				"token=%llu source=%s subsequent_polls=suppressed",
				static_cast<unsigned long long>(token), completionSource);
		}
		return false;
	}

	m_rendererRetirementPending = false;
	m_rendererRetirementWaitLoggedToken = 0;
	if (completion.purpose ==
		RendererRetirementService::Purpose::ApplicationShutdown)
	{
		DebugLog::Log(
			"Renderer shutdown retirement completed: token=%llu renderer=%S "
			"source=%s external_state=%s action=%s",
			static_cast<unsigned long long>(token),
			static_cast<LPCTSTR>(m_retiringRendererName), completionSource,
			completion.externalStateVerified ? "verified" : "unverified",
			!completion.lifecycleComplete ? "backend-retained" :
			completion.releasedForShutdown ? "single-attempt-release" :
			"clean-release");
	}
	if (!completion.lifecycleComplete)
	{
		m_rendererRetirementRetryActive = false;
		m_failedRendererRetirement = std::move(completion.renderer);
        if (m_refreshHandoff == m_failedRendererRetirement)
            m_refreshHandoff.reset();
		m_failedRendererRetirementNextRetryTick = GetTickCount64() + 1000;
		const RendererRetirementService::IncompleteAction action =
			RendererRetirementService::ClassifyIncompleteCompletion(
				m_wantToTerminate, completion.purpose);
		const bool convertHandoffToShutdown = action ==
			RendererRetirementService::IncompleteAction::
				ConvertHandoffToShutdown;
		m_shutdownRendererRetirementBlocked = action ==
			RendererRetirementService::IncompleteAction::RetainFailedShutdown;
		if (convertHandoffToShutdown)
		{
			m_failedRendererRetirementNextRetryTick = 0;
			DebugLog::Log(
				"Renderer retirement purpose conversion: token=%llu "
				"renderer=%S from=replacement-handoff "
				"to=application-shutdown action=queue-same-token-finalization",
				static_cast<unsigned long long>(token),
				static_cast<LPCTSTR>(m_retiringRendererName));
			return true;
		}
		if (m_shutdownRendererRetirementBlocked)
		{
			DebugLog::Log(
				"Renderer shutdown retirement retained: token=%llu renderer=%S "
				"source=%s action=backend-fail-closed automatic_retry=disabled",
				static_cast<unsigned long long>(token),
				static_cast<LPCTSTR>(m_retiringRendererName), completionSource);
			m_rendererState = RendererState::RENDERSTATE_FAILED;
			m_rendererStateText.SetWindowText(TEXT("Shutdown cleanup blocked"));
			return true;
		}
		DebugLog::Log(
			"Renderer retirement incomplete: token=%llu renderer=%S source=%s; "
			"external-state restoration remains pending and replacement is blocked",
			static_cast<unsigned long long>(token),
			static_cast<LPCTSTR>(m_retiringRendererName), completionSource);
		m_rendererState = RendererState::RENDERSTATE_FAILED;
		m_rendererStateText.SetWindowText(TEXT("Display restore pending"));
		return true;
	}
	const bool completedRetry = m_rendererRetirementRetryActive;
	m_rendererRetirementRetryActive = false;
	m_shutdownRendererRetirementBlocked = false;
	m_failedRendererRetirementNextRetryTick = 0;
	// The retiring graph has revoked SetNotifyWindow and its owner apartment is
	// now gone. Remove only its dedicated graph-event wakes before any successor
	// can reuse this message ID. Lifecycle completion has a different message
	// and therefore cannot be consumed by this purge.
	MSG staleGraphEvent = {};
	size_t purgedGraphEvents = 0;
	while (PeekMessage(&staleGraphEvent, GetSafeHwnd(),
		WM_MESSAGE_DIRECTSHOW_NOTIFICATION,
		WM_MESSAGE_DIRECTSHOW_NOTIFICATION, PM_REMOVE))
	{
		++purgedGraphEvents;
	}
	if (purgedGraphEvents != 0)
	{
		DebugLog::Log(
			"DirectShow retiring graph-event wakes purged: count=%zu token=%llu",
			purgedGraphEvents, static_cast<unsigned long long>(token));
	}
	DebugLog::Log(
		"Renderer transition: process=%lu generation=%u event=old-surface-retired "
		"renderer=%S target=%p fullscreen_host=%p fullscreen_intent=%d "
		"cover=%p token=%llu source=%s "
		"wake_posted=%d wake_error=%lu",
		GetCurrentProcessId(), m_retiringRendererGeneration,
		static_cast<LPCTSTR>(m_retiringRendererName),
		m_rendererTargetHwnd,
		m_fullScreenVideoWindow ? m_fullScreenVideoWindow->GetHWND() : nullptr,
		m_rendererFullscreenCheck.GetCheck() ? 1 : 0,
		m_rendererTransitionWindow.GetHWND(),
		static_cast<unsigned long long>(token), completionSource,
		completion.wakePosted ? 1 : 0, completion.wakePostError);
	LogRendererResourceCensus(m_retiringRendererGeneration,
		m_retiringRendererName, token);
	m_retiringRendererName.Empty();
	m_retiringRendererGeneration = 0;
	if (m_queueLaunchContractTerminalFailure)
	{
		m_rendererState = RendererState::RENDERSTATE_FAILED;
		m_rendererStateText.SetWindowText(TEXT("Queue contract failed"));
		m_windowedVideoWindow.ShowLogo(true);
		m_windowedVideoWindow.SetWindowText(
			TEXT("DirectShow queue construction did not match the selected capacity. Use Restart Renderer to retry."));
		m_rendererRestartButton.EnableWindow(true);
		m_rendererResetButton.EnableWindow(false);
	}
	else if (completedRetry)
		m_rendererState = RendererState::RENDERSTATE_UNKNOWN;
	else if (m_rendererState == RendererState::RENDERSTATE_STOPPED)
		m_rendererState = RendererState::RENDERSTATE_UNKNOWN;
	else if (m_rendererState == RendererState::RENDERSTATE_FAILED &&
		!m_wantToTerminate)
	{
		if (m_rendererResetTransitionActive)
		{
			m_rendererState = RendererState::RENDERSTATE_UNKNOWN;
		}
		else
		{
			m_rendererTransitionWindow.Hide();
			m_windowedVideoWindow.ShowLogo(true);
			m_rendererFullscreenCheck.SetCheck(FALSE);
		}
	}
	return true;
}


LRESULT CVideoProcessorDlg::OnMessageRendererDetailString(WPARAM wParam, LPARAM lParam)
{
	CString* pDetailString = (CString*)wParam;
	const uint32_t messageGeneration = static_cast<uint32_t>(lParam);
	const uint32_t currentGeneration =
		m_rendererGeneration.load(std::memory_order_acquire);
	if (RendererGenerationGate::Accept(
		messageGeneration, currentGeneration, m_videoRenderer != nullptr))
		m_rendererDetailStringStatic.SetWindowText(*pDetailString);
	else
		DebugLog::Log(
			"Renderer detail rejected: message_generation=%u "
			"current_generation=%u renderer=%d",
			messageGeneration, currentGeneration, m_videoRenderer ? 1 : 0);

	delete pDetailString;
	return 0;
}

LRESULT CVideoProcessorDlg::OnMessageRendererGraphEvent(
	WPARAM wParam, LPARAM lParam)
{
	const long eventCode = static_cast<long>(wParam);
	const uint32_t messageGeneration = static_cast<uint32_t>(lParam);
	const uint32_t currentGeneration =
		m_rendererGeneration.load(std::memory_order_acquire);
	if (!RendererGenerationGate::Accept(
		messageGeneration, currentGeneration, m_videoRenderer != nullptr) ||
		!m_activeRendererIsDirectShow)
	{
		DebugLog::Log(
			"DirectShow graph event rejected: event=0x%lx "
			"message_generation=%u current_generation=%u renderer=%d "
			"directshow=%d",
			eventCode, messageGeneration, currentGeneration,
			m_videoRenderer ? 1 : 0,
			m_activeRendererIsDirectShow ? 1 : 0);
		return 0;
	}

	DbgLog((LOG_TRACE, 2,
		TEXT("DirectShow graph event received: event=0x%08lX generation=%u"),
		eventCode, messageGeneration));
	switch (eventCode)
	{
	case EC_DISPLAY_CHANGED:
		if (!m_outputReadinessGraphReprimeActive)
			g_displayRefreshRateSampler->ResetMeasurement();
		else
			DebugLog::Log(
				"DirectShow display event belongs to the output-readiness "
				"graph re-prime; preserving its selecting DXGI evidence");
		if (m_rendererState == RendererState::RENDERSTATE_RENDERING &&
			(!m_rendererResetCoordinator ||
				!m_rendererResetCoordinator->GetDiagnostics().hasPending) &&
			GetTickCount64() >= m_queueResetIgnoreEventsUntil)
		{
			RequestRendererReset(
				RendererResetReason::DisplayTransition, true,
				static_cast<UINT>(m_queueResetDelaySeconds * 1000));
		}
		else
		{
			DbgLog((LOG_TRACE, 1,
				TEXT("DirectShow display transition - queue re-prime already pending or suppressed")));
		}
		break;
	case EC_VIDEO_SIZE_CHANGED:
		ASSERT(ClassifyDirectShowGraphEvent(eventCode) ==
			DirectShowGraphEventImpact::GeometryOnly);
		DebugLog::Log(
			"DirectShow video geometry changed: event=EC_VIDEO_SIZE_CHANGED "
			"action=retain-display-timing-and-queue");
		break;
	case EC_WINDOW_DESTROYED:
		DbgLog((LOG_TRACE, 1,
			TEXT("EC_WINDOW_DESTROYED detected - DirectShow window change")));
		break;
	case EC_QUALITY_CHANGE:
		DbgLog((LOG_TRACE, 1,
			TEXT("EC_QUALITY_CHANGE detected - renderer quality adjustment")));
		break;
	case EC_REPAINT:
		break;
	default:
		break;
	}
	return 0;
}


namespace
{
	struct RendererActionEventMessage
	{
		DetectedPictureAspect sourceAspect;
		std::string event;
		double actualRefreshRate = 0.0;
		double requestedRefreshRate = 0.0;
		double previousRefreshRate = 0.0;
		uint32_t rendererGeneration = 0;
	};
}


LRESULT CVideoProcessorDlg::OnMessageRendererActionEvent(
	WPARAM wParam, LPARAM)
{
	std::unique_ptr<RendererActionEventMessage> message(
		reinterpret_cast<RendererActionEventMessage*>(wParam));
	if (!message)
		return 0;
	const uint32_t currentGeneration =
		m_rendererGeneration.load(std::memory_order_acquire);
	const bool activeRendererAccepted = RendererGenerationGate::Accept(
		message->rendererGeneration, currentGeneration,
		m_videoRenderer != nullptr);
	const bool retiringRendererAccepted =
		RendererGenerationGate::AcceptRetiringRefreshRestored(
			message->event, message->rendererGeneration,
			m_retiringRendererActionGeneration);
	if ((!activeRendererAccepted && !retiringRendererAccepted) ||
		!m_profileRuntime.IsInitialized())
	{
		DebugLog::Log(
			"renderer action event rejected: event=%s message_generation=%u "
			"current_generation=%u renderer=%d",
			message->event.c_str(), message->rendererGeneration,
			currentGeneration, m_videoRenderer ? 1 : 0);
		return 0;
	}
	if (message->event == "source.aspect.changed")
	{
		if (m_wantToTerminate || (m_rendererState != RendererState::RENDERSTATE_RENDERING &&
			m_rendererState != RendererState::RENDERSTATE_READY &&
			m_rendererState != RendererState::RENDERSTATE_STARTING))
			return 0;
		std::vector<UnifiedProfileRuntime::ActionInvocation> actions;
		std::string error;
		if (!m_profileRuntime.ObserveSourceAspect(message->sourceAspect, actions, error))
			DebugLog::Log("source.aspect.changed action failed: %s", error.c_str());
		else if (!actions.empty())
			ScheduleUnifiedProfileActions(actions);
		return 0;
	}
	const std::shared_ptr<const UnifiedProfileRuntime::Snapshot> eventSnapshot =
		retiringRendererAccepted ? m_retiringRendererActionSnapshot :
		m_profileRuntime.GetSnapshot();
	const int eventRendererSelectorIndex = retiringRendererAccepted ?
		m_retiringRendererActionSelectorIndex : 0;
	const bool eventRendererIsAlpha = retiringRendererAccepted ?
		m_retiringRendererActionIsAlpha : false;

	const double actualRefreshRate = message->actualRefreshRate;
	const double requestedRefreshRate = message->requestedRefreshRate;
	const double previousRefreshRate = message->previousRefreshRate;
	const EventActionLauncher::ActionValueLookup eventValues =
		[actualRefreshRate, requestedRefreshRate, previousRefreshRate](
			const std::string& variable, std::string& value)
		{
			double number = 0.0;
			if (variable == "actual_refresh") number = actualRefreshRate;
			else if (variable == "requested_refresh") number = requestedRefreshRate;
			else if (variable == "previous_refresh") number = previousRefreshRate;
			else return false;
			for (const double canonical : {
				24000.0 / 1001.0, 30000.0 / 1001.0, 60000.0 / 1001.0 })
			{
				if (std::abs(number - canonical) >= 0.01)
					continue;
				number = canonical < 24.5 ? 23.976 :
					(canonical < 40.0 ? 29.97 : 59.94);
				break;
			}
			std::ostringstream text;
			text.imbue(std::locale::classic());
			text.precision(9);
			text << number;
			value = text.str();
			return true;
		};

	std::vector<UnifiedProfileRuntime::ActionInvocation> actions;
	std::string error;
	if (!m_profileRuntime.CollectActionInvocations(message->event, "refresh",
		nullptr, eventSnapshot, actions, error, eventValues))
	{
		if (retiringRendererAccepted)
		{
			m_retiringRendererActionGeneration = 0;
			m_retiringRendererActionSnapshot.reset();
		}
		DebugLog::Log("renderer action event '%s' was not published: %s",
			message->event.c_str(), error.c_str());
		return 0;
	}
	if (retiringRendererAccepted)
	{
		// Retirement publishes refresh.restored before its lifecycle completion.
		// A queued timer may consume that completion first, so retain the old
		// immutable profile/renderer context until this exact one-shot event runs.
		m_retiringRendererActionGeneration = 0;
		m_retiringRendererActionSnapshot.reset();
		DebugLog::Log(
			"renderer action event accepted from retiring renderer: "
			"event=%s generation=%u selector=%d backend=vp-renderer",
			message->event.c_str(), message->rendererGeneration,
			eventRendererSelectorIndex);
		ScheduleUnifiedProfileActionsForRenderer(actions,
			eventRendererSelectorIndex, eventRendererIsAlpha);
	}
	else
	{
		ScheduleUnifiedProfileActions(actions);
	}
	return 0;
}


LRESULT CVideoProcessorDlg::OnMessageRendererRestartRequired(
	WPARAM, LPARAM lParam)
{
	const uint32_t messageGeneration = static_cast<uint32_t>(lParam);
	const uint32_t currentGeneration =
		m_rendererGeneration.load(std::memory_order_acquire);
	if (!RendererGenerationGate::Accept(
		messageGeneration, currentGeneration, m_videoRenderer != nullptr))
	{
		DebugLog::Log(
			"Renderer restart request rejected: message_generation=%u "
			"current_generation=%u renderer=%d",
			messageGeneration, currentGeneration, m_videoRenderer ? 1 : 0);
		return 0;
	}
	m_postRendererStartRequiresGraph = false;
	m_wantToRestartRenderer = true;
	UpdateState();
	return 0;
}

const char* ResetOriginName(RendererResetOrigin origin)
{
	switch (origin)
	{
	case RendererResetOrigin::UserManual: return "user-manual";
	case RendererResetOrigin::AutomaticProfile: return "automatic-profile";
	case RendererResetOrigin::AutomaticReadiness: return "automatic-readiness";
	case RendererResetOrigin::AutomaticRetargetSettle:
		return "automatic-retarget-settle";
	default: return "unspecified";
	}
}

const char* ResetSubmissionDispositionName(
	RendererResetCoordinator::SubmissionDisposition disposition)
{
	switch (disposition)
	{
	case RendererResetCoordinator::SubmissionDisposition::Selected:
		return "selected";
	case RendererResetCoordinator::SubmissionDisposition::Replaced:
		return "replaced";
	case RendererResetCoordinator::SubmissionDisposition::Coalesced:
		return "coalesced";
	case RendererResetCoordinator::SubmissionDisposition::RejectedStaleBinding:
		return "rejected-stale-binding";
	default: return "rejected-unavailable";
	}
}


LRESULT CVideoProcessorDlg::OnMessageRendererQueueContractChanged(
	WPARAM, LPARAM lParam)
{
	const uint32_t messageGeneration = static_cast<uint32_t>(lParam);
	const uint32_t currentGeneration =
		m_rendererGeneration.load(std::memory_order_acquire);
	if (!RendererGenerationGate::Accept(
		messageGeneration, currentGeneration, m_videoRenderer != nullptr))
	{
		DebugLog::Log(
			"Renderer queue contract wake rejected: message_generation=%u "
			"current_generation=%u renderer=%d",
			messageGeneration, currentGeneration, m_videoRenderer ? 1 : 0);
		return 0;
	}
	EvaluateDirectShowQueueLaunchContract("renderer-contract-wake");
	if (m_wantToRestartRenderer)
		UpdateState();
	return 0;
}


LRESULT CVideoProcessorDlg::OnMessageExternalShortcut(WPARAM wParam,
	LPARAM lParam)
{
	const BYTE supportedModifiers = FCONTROL | FALT | FSHIFT;
	const UINT_PTR repeatFlag = 0x100;
	if (wParam > 0xffff ||
		(static_cast<UINT_PTR>(lParam) &
			~(static_cast<UINT_PTR>(supportedModifiers) | repeatFlag)) != 0)
	{
		DebugLog::Log(
			"External shortcut rejected: key=%llu modifiers=0x%llx reason=invalid-payload",
			static_cast<unsigned long long>(wParam),
			static_cast<unsigned long long>(lParam));
		return 0;
	}

	const WORD key = static_cast<WORD>(wParam);
	const UINT_PTR shortcutFlags = static_cast<UINT_PTR>(lParam);
	const BYTE modifiers = static_cast<BYTE>(shortcutFlags & supportedModifiers);
	const bool repeat = (shortcutFlags & repeatFlag) != 0;
	const bool control = (modifiers & FCONTROL) != 0;
	const bool alt = (modifiers & FALT) != 0;
	const bool shift = (modifiers & FSHIFT) != 0;
	if (MatchesSubtitleShortcut(key, control, shift, alt) &&
		m_rendererState == RendererState::RENDERSTATE_RENDERING && m_videoRenderer)
	{
		if (!repeat)
			AdvanceSubtitlePreviewMode();
		return 1;
	}
	const bool rightAlt = (::GetKeyState(VK_RMENU) & 0x8000) != 0;
	const ACCEL* matchedAccelerator = nullptr;
	for (const ACCEL& accelerator : m_configuredAccelerators)
	{
		if (accelerator.key != key ||
			(accelerator.fVirt & supportedModifiers) != modifiers)
			continue;
		matchedAccelerator = &accelerator;
		break;
	}
	if (!matchedAccelerator && rightAlt)
	{
		for (const ACCEL& accelerator : m_configuredAccelerators)
		{
			if (accelerator.cmd == ID_COMMAND_FULLSCREEN_TOGGLE &&
				accelerator.key == key &&
				ConfigurationLiveApply::FullscreenShortcutModifiersMatch(
					(accelerator.fVirt & FCONTROL) != 0,
					(accelerator.fVirt & FALT) != 0,
					(accelerator.fVirt & FSHIFT) != 0,
					control, alt, shift, rightAlt))
			{
				matchedAccelerator = &accelerator;
				break;
			}
		}
	}
	if (matchedAccelerator)
	{
		const BOOL posted = PostMessage(WM_COMMAND,
			MAKEWPARAM(matchedAccelerator->cmd, 1), 0);
		DebugLog::Log(
			"External shortcut dispatch: key=%u modifiers=0x%02x command=%u posted=%d",
			static_cast<unsigned>(key), static_cast<unsigned>(modifiers),
			static_cast<unsigned>(matchedAccelerator->cmd), posted ? 1 : 0);
		return posted ? 1 : 0;
	}

	DebugLog::Log(
		"External shortcut rejected: key=%u modifiers=0x%02x reason=not-configured",
		static_cast<unsigned>(key), static_cast<unsigned>(modifiers));
	return 0;
}


bool CVideoProcessorDlg::MatchesSubtitleShortcut(unsigned key, bool control, bool shift, bool alt) const
{
    for(const auto& binding:m_configuredAccelerators)
        if(binding.cmd==ID_COMMAND_SUBTITLE_TOGGLE && IsSubtitlePreviewShortcut(key,control,shift,alt,
            binding.key,(binding.fVirt&FCONTROL)!=0,(binding.fVirt&FSHIFT)!=0,(binding.fVirt&FALT)!=0)) return true;
    return false;
}

void CVideoProcessorDlg::OnCommandSubtitleToggle()
{
    // Windowed/fullscreen key paths and the background observer each suppress
    // auto-repeat before dispatching this command.
    AdvanceSubtitlePreviewMode();
}

bool CVideoProcessorDlg::AdvanceSubtitlePreviewMode()
{
	if (!m_videoRenderer ||
		m_rendererState != RendererState::RENDERSTATE_RENDERING)
		return false;
	SubtitlePreviewMode mode = SubtitlePreviewMode::None;
	if (!m_videoRenderer->CycleSubtitlePreviewMode(mode))
	{
		DebugLog::Log(
			"SUBTITLE PREVIEW: Ctrl+Shift+T is unavailable for the active renderer");
		return false;
	}
	DebugLog::Log("SUBTITLE PREVIEW: selected %s",
		SubtitlePreviewModeName(mode));
	return true;
}


LRESULT CVideoProcessorDlg::OnMessageFullscreenHostResized(
	WPARAM wParam, LPARAM lParam)
{
	const HWND host = reinterpret_cast<HWND>(wParam);
	const bool currentFullscreenHost = m_fullScreenVideoWindow &&
		m_fullScreenVideoWindow->GetHWND() == host &&
		m_rendererTargetHwnd == host;
	const bool rendererNotified = currentFullscreenHost && m_videoRenderer &&
		!RendererResetOperationInProgress();
	if (rendererNotified)
		m_videoRenderer->OnSize();

	RECT rect{};
	const BOOL haveRect = host && ::IsWindow(host) &&
		::GetWindowRect(host, &rect);
	DebugLog::Log(
		"Fullscreen host resize: host=%p size=%dx%d current_target=%d "
		"renderer_notified=%d reset_active=%d rect=%ld,%ld-%ld,%ld",
		host, LOWORD(lParam), HIWORD(lParam),
		currentFullscreenHost ? 1 : 0, rendererNotified ? 1 : 0,
		RendererResetOperationInProgress() ? 1 : 0,
		haveRect ? rect.left : 0, haveRect ? rect.top : 0,
		haveRect ? rect.right : 0, haveRect ? rect.bottom : 0);
	return 0;
}

//
// Command handlers
//


void CVideoProcessorDlg::OnCommandFullScreenToggle()
{
	const bool requested =
		m_rendererFullscreenCheck.GetCheck() == BST_CHECKED;
	const bool active = m_fullScreenVideoWindow &&
		IsWindow(m_fullScreenVideoWindow->GetHWND()) &&
		::IsWindowVisible(m_fullScreenVideoWindow->GetHWND());
	auto transitionDirection = ConfigurationLiveApply::
		FullscreenTransitionDirection::None;
	if (m_fullscreenRetargetPending)
	{
		transitionDirection = m_fullscreenRetargetExiting ?
			ConfigurationLiveApply::FullscreenTransitionDirection::Exiting :
			ConfigurationLiveApply::FullscreenTransitionDirection::Entering;
	}
	else if (m_alphaHostTransitionPending)
	{
		transitionDirection = requested ?
			ConfigurationLiveApply::FullscreenTransitionDirection::Entering :
			ConfigurationLiveApply::FullscreenTransitionDirection::Exiting;
	}
	const auto action = ConfigurationLiveApply::ResolveFullscreenToggle(
		requested, active, transitionDirection);
	m_rendererFullscreenCheck.SetCheck(
		ConfigurationLiveApply::FullscreenRequestedAfterToggle(action) ?
		BST_CHECKED : BST_UNCHECKED);
	DebugLog::Log(
		"Fullscreen session toggle: configured=%d requested_before=%d "
		"active=%d transition=%s action=%s requested_after=%d",
		m_rendererFullScreenStart ? 1 : 0, requested ? 1 : 0,
		active ? 1 : 0,
		transitionDirection == ConfigurationLiveApply::
			FullscreenTransitionDirection::Entering ? "entering" :
			transitionDirection == ConfigurationLiveApply::
				FullscreenTransitionDirection::Exiting ? "exiting" : "none",
		action == ConfigurationLiveApply::FullscreenToggleAction::CancelPending ?
			"cancel-pending" :
			action == ConfigurationLiveApply::FullscreenToggleAction::ExitFullscreen ?
				"exit" : "enter",
		m_rendererFullscreenCheck.GetCheck() == BST_CHECKED ? 1 : 0);
	OnBnClickedRendererFullScreenCheck();
}


void CVideoProcessorDlg::OnCommandFullScreenExit()
{
	// If fullscreen toggle off, else do nothing
	if (m_rendererFullscreenCheck.GetCheck())
		OnCommandFullScreenToggle();
}


void CVideoProcessorDlg::OnCommandRendererReset()
{
	if (m_videoRenderer)
	{
		RequestRendererReset(RendererResetReason::Manual, true, 0,
			RendererResetOrigin::UserManual);
		DEBUGLOG("OnCommandRendererReset");
	}
}

void CVideoProcessorDlg::OnCommandRendererRestart()
{
	OnBnClickedRendererRestart();
}


void CVideoProcessorDlg::OnCommandDisplayRuleAuto()
{
	if (!m_videoRenderer)
		return;

	CString activeRule;
	bool rendererRestartRequired = false;
	if (!m_videoRenderer->SelectDisplayRule(TEXT("auto"), activeRule,
		rendererRestartRequired))
	{
		DEBUGLOG("Automatic display-rule selection ignored: selected renderer does not support display rules");
		return;
	}

	DEBUGLOG("Automatic display-rule selection requested: %s", activeRule.GetString());
	if (rendererRestartRequired)
	{
		m_postRendererStartRequiresGraph = false;
		m_wantToRestartRenderer = true;
		UpdateState();
	}
}


void CVideoProcessorDlg::OnCommandShaderRule(UINT commandId)
{
	const auto rule = m_shaderShortcutRules.find(static_cast<WORD>(commandId));
	if (rule == m_shaderShortcutRules.end())
		return;

	CString replacedSelector;
	if (m_shaderShortcutDebounce.HasPending())
	{
		const auto replaced = m_shaderShortcutRules.find(
			static_cast<WORD>(m_shaderShortcutDebounce.PendingCommand()));
		if (replaced != m_shaderShortcutRules.end())
			replacedSelector = replaced->second;
	}
	m_shaderShortcutDebounce.Queue(commandId, GetTickCount64());
	KillTimer(SHADER_SHORTCUT_DEBOUNCE_TIMER_ID);
	SetTimer(SHADER_SHORTCUT_DEBOUNCE_TIMER_ID,
		SHADER_SHORTCUT_DEBOUNCE_MS, nullptr);
	DEBUGLOG(
		"Shader shortcut pending selector='%S' debounce=%ums replaced='%S'",
		static_cast<LPCTSTR>(rule->second),
		static_cast<unsigned int>(SHADER_SHORTCUT_DEBOUNCE_MS),
		static_cast<LPCTSTR>(replacedSelector));
}


void CVideoProcessorDlg::ApplyShaderRuleCommand(UINT commandId)
{
	const auto rule = m_shaderShortcutRules.find(static_cast<WORD>(commandId));
	if (rule == m_shaderShortcutRules.end() || !m_videoRenderer)
		return;
	CString selector = rule->second;
	const std::string requested = CStringA(selector).GetString();
	constexpr const char* cyclePrefix = "@shader-cycle:";
	if (requested.rfind(cyclePrefix, 0) == 0)
	{
		std::vector<std::string> candidates;
		std::stringstream values(requested.substr(std::strlen(cyclePrefix)));
		std::string candidate;
		while (std::getline(values, candidate, '|'))
			if (!candidate.empty()) candidates.push_back(candidate);
		if (candidates.empty()) return;
		const std::string current = CStringA(m_requestedShaderSelector).GetString();
		auto active = std::find(candidates.begin(), candidates.end(), current);
		const size_t next = active == candidates.end() ? 0 :
			(static_cast<size_t>(active - candidates.begin()) + 1) % candidates.size();
		selector = CString(CStringA(candidates[next].c_str()));
		DEBUGLOG("NLS cycle shortcut selected '%S'", static_cast<LPCTSTR>(selector));
	}

	CString activeRule;
	bool rendererRestartRequired = false;
	if (!m_videoRenderer->SelectShaderRule(selector, activeRule,
		rendererRestartRequired))
	{
		DEBUGLOG("Shader rule '%S' ignored: selected renderer does not support it or the rule is invalid",
			static_cast<LPCTSTR>(rule->second));
		return;
	}
	m_requestedShaderSelector = selector;
	m_requestedShaderProfiles.clear();
	m_hasRequestedShaderProfiles = false;
	PublishActiveProfileStatus();
	// Explicit shader shortcuts update the resolved section selection before the
	// render thread consumes it. Publish that selection now so terminal choices
	// such as NLS Off receive the same transient feedback as active NLS modes.
	PublishProfileChangeOverlay(m_profileRuntime.GetSnapshot(), true);
	DEBUGLOG("Shader rule changed to '%S'", static_cast<LPCTSTR>(activeRule));
	if (rendererRestartRequired)
	{
		DEBUGLOG("Shader rule aspect ratio changed; restarting renderer to renegotiate media type");
		m_postRendererStartRequiresGraph = false;
		m_wantToRestartRenderer = true;
		UpdateState();
	}
}


bool CVideoProcessorDlg::ApplyRequestedShaderSelection()
{
	if (!m_videoRenderer)
		return true;
	if (m_hasRequestedShaderProfiles)
	{
		CString activeState;
		bool rendererRestartRequired = false;
		if (!m_videoRenderer->SelectShaderProfiles(m_requestedShaderProfiles,
			activeState, rendererRestartRequired))
		{
			DEBUGLOG("Resolved shader profiles are not applicable to the newly built renderer");
			return false;
		}
		if (rendererRestartRequired)
			m_wantToRestartRenderer = true;
		PublishActiveProfileStatus();
		return true;
	}
	if (m_requestedShaderSelector.IsEmpty())
	{
		PublishActiveProfileStatus();
		return true;
	}

	CString activeRule;
	bool rendererRestartRequired = false;
	if (!m_videoRenderer->SelectShaderRule(
		m_requestedShaderSelector, activeRule, rendererRestartRequired))
	{
		DEBUGLOG(
			"Shader selector '%S' is not applicable to the newly built renderer",
			static_cast<LPCTSTR>(m_requestedShaderSelector));
		return false;
	}
	DEBUGLOG(
		"Shader selector '%S' restored on the newly built renderer as '%S'",
		static_cast<LPCTSTR>(m_requestedShaderSelector),
		static_cast<LPCTSTR>(activeRule));
	if (rendererRestartRequired)
	{
		DEBUGLOG(
			"Restored shader selector requested an additional renderer negotiation");
		m_wantToRestartRenderer = true;
	}
	PublishActiveProfileStatus();
	return true;
}


void CVideoProcessorDlg::OnCommandDisplayRule(UINT commandId)
{
	const auto unifiedKey = m_unifiedProfileShortcutKeys.find(static_cast<WORD>(commandId));
	if (unifiedKey != m_unifiedProfileShortcutKeys.end())
	{
		const auto pairedRenderer =
			m_rendererShortcutIndices.find(static_cast<WORD>(commandId));
		if (pairedRenderer != m_rendererShortcutIndices.end())
			SelectRendererFromShortcut(pairedRenderer->second);
		const DWORD commandTime = static_cast<DWORD>(GetMessageTime());
		if (m_lastUnifiedProfileCommand == commandId &&
			commandTime - m_lastUnifiedProfileCommandTime < 100)
		{
			DEBUGLOG("Unified profile key repeat suppressed: %S",
				static_cast<LPCTSTR>(unifiedKey->second));
			return;
		}
		m_lastUnifiedProfileCommand = static_cast<WORD>(commandId);
		m_lastUnifiedProfileCommandTime = commandTime;
		UnifiedProfileRuntime::SelectionResult result;
		std::string error;
		if (!m_profileRuntime.SelectCycleKey(
			CStringA(unifiedKey->second).GetString(),
			GetUnifiedProfileSourceLookup(), result, error))
		{
			DebugLog::Log("Unified profile key '%s' is unavailable: %s",
				CStringA(unifiedKey->second).GetString(),
				error.c_str());
			return;
		}
		const bool cycleSelection = !result.selections.empty();
		// Existing per-profile shortcuts keep their current behavior. A chord
		// becomes a normal selector only when it did not match any cycle group.
		if (result.selections.empty() && !m_profileRuntime.SelectKey(
			CStringA(unifiedKey->second).GetString(),
			GetUnifiedProfileSourceLookup(), result, error))
		{
			DebugLog::Log("Unified profile key '%s' is unavailable: %s",
				CStringA(unifiedKey->second).GetString(), error.c_str());
			return;
		}
		std::ostringstream activeProfiles;
		for (size_t index = 0; index < result.selections.size(); ++index)
		{
			if (index != 0) activeProfiles << ", ";
			activeProfiles << result.selections[index].group << "="
				<< RendererProfileConfig::FormatSelection(
					result.selections[index].profiles);
		}
		DebugLog::Log("Unified profile key selected: %s",
			activeProfiles.str().c_str());
		ApplyUnifiedProfileSelection(result, "shortcut:" +
			std::string(CStringA(unifiedKey->second).GetString()),
			cycleSelection ? ProfileSelectionOrigin::Cycle : ProfileSelectionOrigin::Manual);
		return;
	}
	const auto rule = m_displayRuleShortcutRules.find(static_cast<WORD>(commandId));
	if (rule == m_displayRuleShortcutRules.end() || !m_videoRenderer)
		return;

	CString activeRule;
	bool rendererRestartRequired = false;
	if (!m_videoRenderer->SelectDisplayRule(rule->second, activeRule,
		rendererRestartRequired))
	{
		DEBUGLOG("Display rule '%S' is unavailable",
			static_cast<LPCTSTR>(rule->second));
		return;
	}

	DEBUGLOG("Manual display rule selected: %S",
		static_cast<LPCTSTR>(activeRule));
	if (rendererRestartRequired)
	{
		m_postRendererStartRequiresGraph = false;
		m_wantToRestartRenderer = true;
		UpdateState();
	}
}

void CVideoProcessorDlg::OnCommandRendererSelect(UINT commandId)
{
	const auto shortcut =
		m_rendererShortcutIndices.find(static_cast<WORD>(commandId));
	if (shortcut == m_rendererShortcutIndices.end())
		return;

	SelectRendererFromShortcut(shortcut->second);
}

void CVideoProcessorDlg::SelectRendererFromShortcut(unsigned int oneBasedIndex)
{
	if (oneBasedIndex == 0 ||
		oneBasedIndex > static_cast<unsigned int>(m_rendererCombo.GetCount()))
	{
		DEBUGLOG(
			"Renderer shortcut render.%u ignored: only %d renderers are available",
			oneBasedIndex,
			m_rendererCombo.GetCount());
		return;
	}

	const int comboIndex = static_cast<int>(oneBasedIndex - 1);
	CString rendererName;
	m_rendererCombo.GetLBText(comboIndex, rendererName);
	if (m_rendererCombo.GetCurSel() == comboIndex)
	{
		EstablishSessionRendererOverrideFromSelection(
			"renderer-shortcut-already-selected");
		RefreshUnifiedProfilesForRuleContext("renderer-shortcut");
		DEBUGLOG("Renderer shortcut render.%u already selected: %s",
			oneBasedIndex,
			rendererName.GetString());
		return;
	}

	m_rendererCombo.SetCurSel(comboIndex);
	EstablishSessionRendererOverrideFromSelection("renderer-shortcut");
	DEBUGLOG("Renderer shortcut render.%u selected: %s",
		oneBasedIndex,
		rendererName.GetString());
	UpdateRendererBackendUi();
	RefreshUnifiedProfilesForRuleContext("renderer-shortcut");
	OnBnClickedRendererRestart();
}



void CVideoProcessorDlg::OnCommandPQSet()
{
	m_rendererTransferFunctionCombo.SetCurSel(1);
	OnBnClickedRendererRestart();
}


void CVideoProcessorDlg::OnCommandAutoSet()
{
	m_rendererTransferFunctionCombo.SetCurSel(0);
	OnBnClickedRendererRestart();
}

void CVideoProcessorDlg::OnCommandToggleNoUi()
{
	// TranslateAccelerator repeats WM_COMMAND while a shortcut is held. Video
	// Only is a state toggle, so treat its keyboard shortcut as edge-triggered:
	// one transition on key-down, then wait for the matching key-up below.
	const bool videoOnlyKeyDown =
		(::GetAsyncKeyState(
			ConfigurationLiveApply::VideoOnlyToggleDefaultKey) & 0x8000) != 0;
	if (videoOnlyKeyDown && m_noUiToggleShortcutLatched)
	{
		DebugLog::Log("Runtime UI shortcut suppressed: held key auto-repeat");
		return;
	}
	if (videoOnlyKeyDown)
		m_noUiToggleShortcutLatched = true;

	DebugLog::Log("Runtime UI shortcut requested: noui=%d layout_applied=%d",
		m_hideUI ? 1 : 0, m_noUiLayoutApplied ? 1 : 0);
	if (m_hideUI)
	{
		m_hideUI = false;
		RestoreNormalUiLayout();
	}
	else
	{
		m_hideUI = true;
		ApplyNoUiLayout();
	}

	// Do not restart the low-level shortcut observer during the Ctrl+U command
	// that it dispatched. Restarting clears its pressed-key set before Ctrl+U is
	// released, causing the held key to be seen as a fresh command and rapidly
	// re-entering this presentation toggle. The existing observer remains valid
	// across Video Only; configuration changes still rebuild it separately.
	DebugLog::Log("Runtime UI shortcut complete: noui=%d layout_applied=%d fullscreen=%d renderer_state=%d",
		m_hideUI ? 1 : 0,
		m_noUiLayoutApplied ? 1 : 0,
		m_rendererFullscreenCheck.GetCheck() == BST_CHECKED ? 1 : 0,
		static_cast<int>(m_rendererState));
}

void CVideoProcessorDlg::OnCommandConfigEditor()
{
	const ULONGLONG now = ::GetTickCount64();
	// UpdateConfigurationEditorModal no longer polls or expires reveal state.
	// Therefore an explicit shortcut must always begin a fresh attempt; otherwise
	// one failed cold launch permanently coalesces every later user request.
	m_configurationEditorActivationPending = true;
	m_configurationEditorFallbackLaunched = false;
	m_configurationEditorRevealAcknowledged = false;
	m_configurationEditorActivationAcknowledgedTick = 0;
	m_configurationEditorForegroundFallbackAttempted = false;
	m_configurationEditorActivationAttempts = 0;
	m_configurationEditorRevealStartedTick = now;
	m_configurationEditorLastRevealAttemptTick = 0;
	DebugLog::Log(
		"Configuration editor fresh reveal intent started: timeout_ms=20000");
	// Config normally stays warm in the tray.  A reveal through its stable
	// process event bypasses the association/reveal path below, so refresh the
	// presentation target first.  Otherwise Config can retain the monitor from
	// the previous reveal after VP has moved, or after fullscreen has retargeted
	// a different display.
	HWND existingEditor = FindConfigurationEditorForCurrentInstallation();
	if (!existingEditor && IsConfigurationEditorTopLevel(
		m_configurationEditorHwnd, m_configurationEditorProcessId, false))
	{
		existingEditor = m_configurationEditorHwnd;
	}
	TrackConfigurationEditor(existingEditor);
	if (existingEditor)
		PublishConfigurationEditorPresentationTarget(existingEditor);
	if (m_configurationEditorProcessId &&
		SignalConfigurationEditorReveal(m_configurationEditorProcessId))
	{
		m_configurationEditorActivationPending = false;
		m_configurationEditorRevealAcknowledged = true;
		m_configurationEditorActivationAcknowledgedTick = now;
		DebugLog::Log(
			"Configuration editor reveal signaled through stable process endpoint: pid=%lu",
			m_configurationEditorProcessId);
		return;
	}
	if (existingEditor && m_configurationEditorProcessId &&
		SignalConfigurationEditorReveal(m_configurationEditorProcessId))
	{
		m_configurationEditorActivationPending = false;
		m_configurationEditorRevealAcknowledged = true;
		m_configurationEditorActivationAcknowledgedTick = now;
		DebugLog::Log(
			"Configuration editor reveal signaled after process discovery: pid=%lu",
			m_configurationEditorProcessId);
		return;
	}
	if (existingEditor && m_configurationEditorActivationAttempts == 0)
	{
		++m_configurationEditorActivationAttempts;
		const bool acknowledged =
			RequestConfigurationEditorReveal(existingEditor);
		m_configurationEditorRevealAcknowledged = acknowledged;
		m_configurationEditorActivationAcknowledgedTick = now;
		m_configurationEditorLastRevealAttemptTick = now;
		m_configurationEditorActivationPending = false;
		DebugLog::Log(
			"Configuration editor explicit reveal dispatched once: acknowledged=%d",
			acknowledged ? 1 : 0);
		return;
	}
	if (existingEditor)
	{
		DebugLog::Log(
			"Configuration editor reveal coalesced: explicit activation already dispatched");
		return;
	}
	if (m_configurationEditorFallbackLaunched)
	{
		DebugLog::Log(
			"Configuration editor reveal still pending: launch already attempted association=%p",
			reinterpret_cast<void*>(existingEditor));
		return;
	}
	std::wstring executablePath;
	if (!GetApplicationDirectory(executablePath))
		return;
	const std::wstring editorPath = ConfigurationEditorPath(executablePath);
	const std::wstring editorDirectory =
		ConfigurationEditorDirectory(executablePath);
	if (GetFileAttributesW(editorPath.c_str()) == INVALID_FILE_ATTRIBUTES)
	{
		m_configurationEditorActivationPending = false;
		m_configurationEditorRevealStartedTick = 0;
		DEBUGLOG("Configuration editor is not installed at config\\VideoProcessorConfig.exe");
		AfxMessageBox(L"config\\VideoProcessorConfig.exe is not installed.");
		return;
	}

	ConfigFile config;
	std::wstring configPath = executablePath + L"VideoProcessor.cfg";
	if (config.Load() && !config.GetLoadedPath().empty())
	{
		const int length = MultiByteToWideChar(CP_ACP, 0,
			config.GetLoadedPath().c_str(), -1, nullptr, 0);
		if (length > 1)
		{
			configPath.assign(static_cast<size_t>(length), L'\0');
			MultiByteToWideChar(CP_ACP, 0, config.GetLoadedPath().c_str(), -1,
				&configPath[0], length);
			configPath.pop_back();
		}
	}
	// Use the stable main dialog as the cross-process owner. Config remains in
	// the normal z-order band; VP suspends exclusive fullscreen while it is open.
	const HWND editorOwner = ConfigurationEditorOwner();
	wchar_t arguments[2 * MAX_PATH + 120] = {};
	swprintf_s(arguments,
		L"--config \"%s\" --discover --owner %llu --owner-process %lu",
		configPath.c_str(),
		static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(editorOwner)),
		GetCurrentProcessId());
	const HINSTANCE result = ShellExecuteW(GetSafeHwnd(), L"open", editorPath.c_str(),
		arguments, editorDirectory.c_str(), SW_SHOWNORMAL);
	if (reinterpret_cast<INT_PTR>(result) <= 32)
	{
		m_configurationEditorActivationPending = false;
		m_configurationEditorFallbackLaunched = false;
		m_configurationEditorRevealAcknowledged = false;
		m_configurationEditorActivationAcknowledgedTick = 0;
		m_configurationEditorRevealStartedTick = 0;
		AfxMessageBox(L"Could not launch VideoProcessorConfig.exe.");
	}
	else
	{
		m_configurationEditorFallbackLaunched = true;
	}
}

void CVideoProcessorDlg::StartConfigurationEditorInTray()
{
	// Config's hardware discovery touches capture, display, and renderer
	// registrations.  Keep that independent work out of VP's startup path so
	// the editor is already warm in the notification area when it is needed.
	std::wstring executablePath;
	if (!GetApplicationDirectory(executablePath))
		return;
	const std::wstring editorPath = ConfigurationEditorPath(executablePath);
	const std::wstring editorDirectory =
		ConfigurationEditorDirectory(executablePath);
	if (GetFileAttributesW(editorPath.c_str()) == INVALID_FILE_ATTRIBUTES)
	{
		DEBUGLOG("Configuration editor warm start skipped: executable is not installed");
		return;
	}

	ConfigFile config;
	std::wstring configPath = executablePath + L"VideoProcessor.cfg";
	if (config.Load() && !config.GetLoadedPath().empty())
	{
		const int length = MultiByteToWideChar(CP_ACP, 0,
			config.GetLoadedPath().c_str(), -1, nullptr, 0);
		if (length > 1)
		{
			configPath.assign(static_cast<size_t>(length), L'\0');
			MultiByteToWideChar(CP_ACP, 0, config.GetLoadedPath().c_str(), -1,
				&configPath[0], length);
			configPath.pop_back();
		}
	}

	wchar_t arguments[2 * MAX_PATH + 32] = {};
	swprintf_s(arguments, L"--config \"%s\" --discover --background", configPath.c_str());
	const HINSTANCE result = ShellExecuteW(GetSafeHwnd(), L"open", editorPath.c_str(),
		arguments, editorDirectory.c_str(), SW_HIDE);
	if (reinterpret_cast<INT_PTR>(result) <= 32)
		DEBUGLOG("Configuration editor warm start failed result=%p", result);
	else
		DEBUGLOG("Configuration editor warm start requested");
}

void CVideoProcessorDlg::OnCommandResetStats()
{
    if (m_videoRenderer && m_rendererState == RendererState::RENDERSTATE_RENDERING)
        UpdateStatsOverlay(true);
}

void CVideoProcessorDlg::OnCommandToggleStatsOverlay()
{
	DebugLog::Log(
		"Keyboard command handler: command=toggle-stats requested_before=%d renderer_state=%d generation=%u retirement_pending=%d reset_active=%d foreground=%p focus=%p",
		m_statsOverlayRequestedVisible ? 1 : 0,
		static_cast<int>(m_rendererState),
		m_rendererGeneration.load(std::memory_order_acquire),
		m_rendererRetirementPending ? 1 : 0,
		RendererResetOperationInProgress() ? 1 : 0,
		reinterpret_cast<void*>(::GetForegroundWindow()),
		reinterpret_cast<void*>(::GetFocus()));
	if (!m_statsOverlay)
	{
		DebugLog::Log("Keyboard command handler: command=toggle-stats result=no-overlay");
		return;
	}
	m_statsOverlayRequestedVisible = !m_statsOverlayRequestedVisible;
	if (m_statsOverlayRequestedVisible)
		SetTimer(ASPECT_OSD_TIMER_ID, 150, nullptr);
	else
		KillTimer(ASPECT_OSD_TIMER_ID);
	ApplyStatsOverlayForActiveRenderer();
	DebugLog::Log(
		"Keyboard command handler: command=toggle-stats result=applied requested_after=%d",
		m_statsOverlayRequestedVisible ? 1 : 0);
}

void CVideoProcessorDlg::OnCommandCaptureRenderedOutput()
{
	CString status;
	const bool accepted = m_videoRenderer &&
		m_videoRenderer->RequestRenderedOutputCapture(status);
	if (status.IsEmpty())
		status = accepted ? TEXT("Rendered-output capture queued") :
			TEXT("Rendered-output capture is unavailable");
	DebugLog::Log(
		"Rendered-output capture command: accepted=%d renderer_state=%d detail=%ls",
		accepted ? 1 : 0, static_cast<int>(m_rendererState),
		static_cast<LPCWSTR>(status));
	OnRendererDetailString(
		status, m_rendererGeneration.load(std::memory_order_acquire));
}

void CVideoProcessorDlg::OnCommandCaptureAnalysisDiagnostics(bool includeFrames)
{
	auto& trace = AnalysisDiagnosticTrace::Instance();
	const AnalysisDiagnosticTraceStatus before = trace.Status();
	AnalysisDiagnosticCaptureResult result =
		AnalysisDiagnosticCaptureResult::InvalidRequest;
	if (includeFrames && !before.producerConnected)
		result = AnalysisDiagnosticCaptureResult::NoProducer;
	else if (includeFrames && !before.frameCaptureSupported)
		result = AnalysisDiagnosticCaptureResult::FrameCaptureUnavailable;
	else
		result = trace.StartCapture(includeFrames, true);

	const AnalysisDiagnosticTraceStatus status = trace.Status();
	CString message;
	UINT icon = MB_ICONINFORMATION;
	switch (result)
	{
	case AnalysisDiagnosticCaptureResult::Started:
		message = TEXT("Analysis diagnostic capture started.");
		break;
	case AnalysisDiagnosticCaptureResult::AlreadyRecording:
		message = TEXT("An analysis diagnostic capture is already running.");
		break;
	case AnalysisDiagnosticCaptureResult::NoProducer:
		message = TEXT("The active renderer has no connected analysis diagnostics producer. No capture was started.");
		icon = MB_ICONWARNING;
		break;
	case AnalysisDiagnosticCaptureResult::FrameCaptureUnavailable:
		message = TEXT("The active renderer does not support input-frame capture. No capture was started.");
		icon = MB_ICONWARNING;
		break;
	case AnalysisDiagnosticCaptureResult::Busy:
		message = TEXT("The analysis diagnostic recorder is busy. No capture was started.");
		icon = MB_ICONWARNING;
		break;
	case AnalysisDiagnosticCaptureResult::InvalidRequest:
	default:
		message = TEXT("The analysis diagnostic capture request was invalid. No capture was started.");
		icon = MB_ICONERROR;
		break;
	}

	if (status.recording)
	{
		CString progress;
		progress.Format(TEXT("\n\nRecording: %s\nRecords written: %llu\nInput frames written: %llu"),
			status.includeFrames ? TEXT("diagnostics and input frames") :
			TEXT("diagnostics only"),
			static_cast<unsigned long long>(status.recordsWritten),
			static_cast<unsigned long long>(status.framesWritten));
		message += progress;
	}
	if (result == AnalysisDiagnosticCaptureResult::Started ||
		result == AnalysisDiagnosticCaptureResult::AlreadyRecording)
	{
		const CString outputPath =
			AnalysisDiagnosticPathToCString(status.outputPath);
		if (!outputPath.IsEmpty())
		{
			message += TEXT("\n\nOutput folder:\n");
			message += outputPath;
		}
	}

	DebugLog::Log(
		"Analysis diagnostic capture request: include_frames=%d result=%u "
		"recording=%d producer=%d frame_capture_supported=%d records=%llu "
		"frames=%llu output=%s",
		includeFrames ? 1 : 0, static_cast<unsigned int>(result),
		status.recording ? 1 : 0, status.producerConnected ? 1 : 0,
		status.frameCaptureSupported ? 1 : 0,
		static_cast<unsigned long long>(status.recordsWritten),
		static_cast<unsigned long long>(status.framesWritten),
		status.outputPath);
	if (result == AnalysisDiagnosticCaptureResult::Started ||
		result == AnalysisDiagnosticCaptureResult::AlreadyRecording)
	{
		if (!m_analysisDiagnosticCaptionActive)
			GetWindowText(m_analysisDiagnosticCaptionBeforeStatus);
		CString caption = m_analysisDiagnosticCaptionBeforeStatus;
		caption += TEXT(" - ");
		caption += result == AnalysisDiagnosticCaptureResult::Started ?
			TEXT("Analysis diagnostics recording") :
			TEXT("Analysis diagnostics already recording");
		if (status.includeFrames)
			caption += TEXT(" with input frames");
		SetWindowText(caption);
		m_analysisDiagnosticCaptionActive = true;
		m_analysisDiagnosticCaptionUntilTick = GetTickCount64() + 5000;
		if (SetTimer(ANALYSIS_DIAGNOSTIC_STATUS_TIMER_ID, 5000, nullptr) == 0)
		{
			SetWindowText(m_analysisDiagnosticCaptionBeforeStatus);
			m_analysisDiagnosticCaptionBeforeStatus.Empty();
			m_analysisDiagnosticCaptionUntilTick = 0;
			m_analysisDiagnosticCaptionActive = false;
			DebugLog::Log(
				"Analysis diagnostic capture status caption unavailable: timer creation failed");
		}
		return;
	}
	::MessageBoxW(GetSafeHwnd(), message, L"Analysis diagnostics",
		MB_OK | icon);
}

void CVideoProcessorDlg::ApplyStatsOverlayForActiveRenderer()
{
	if (!m_statsOverlay)
		return;
	if (!m_videoRenderer || !m_videoRenderer->SupportsNativeStatsOverlay())
		return;
	if (m_statsOverlayRequestedVisible)
		UpdateStatsOverlay();
	else
		m_videoRenderer->SetNativeStatsOverlay(nullptr, 0, 0, 0, 0);
}

//
// ICaptureDeviceDiscovererCallback
//


void CVideoProcessorDlg::OnCaptureDeviceFound(ACaptureDeviceComPtr& captureDevice)
{
	// WARNING: Most likely to be called from some internal capture card thread!

	assert(captureDevice);

	PostMessage(
		WM_MESSAGE_CAPTURE_DEVICE_FOUND,
		(WPARAM)captureDevice.Detach(),
		0);
}


void CVideoProcessorDlg::OnCaptureDeviceLost(ACaptureDeviceComPtr& captureDevice)
{
	// WARNING: Most likely to be called from some internal capture card thread!

	assert(captureDevice);

	PostMessage(
		WM_MESSAGE_CAPTURE_DEVICE_LOST,
		(WPARAM)captureDevice.Detach(),
		0);
}

//
// ICaptureDeviceCallback
//


void CVideoProcessorDlg::OnCaptureDeviceState(CaptureDeviceState state)
{
	// WARNING: Often, but not always, called from some internal capture card thread!

	PostMessage(
		WM_MESSAGE_CAPTURE_DEVICE_STATE_CHANGE,
		state,
		0);
}


void CVideoProcessorDlg::OnCaptureDeviceCardStateChange(CaptureDeviceCardStateComPtr cardState)
{
	// WARNING: Most likely to be called from some internal capture card thread!

	assert(cardState);

	PostMessage(
		WM_MESSAGE_CAPTURE_DEVICE_CARD_STATE_CHANGE,
		(WPARAM)cardState.Detach(),
		0);
}


void CVideoProcessorDlg::OnCaptureDeviceVideoStateChange(
	ACaptureDevice* source,
	CaptureRunToken captureRunToken,
	VideoStateComPtr videoState)
{
	// WARNING: Most likely to be called from some internal capture card thread!

	assert(videoState);
	assert(source);

	std::lock_guard<std::mutex> sourceLock(
		m_captureVideoStateNotificationMutex);
	if (source != m_captureVideoStateSource ||
		captureRunToken != m_captureVideoStateSourceEpoch)
	{
		DebugLog::Log(
			"Capture video-state callback ignored for stale capture run: "
			"epoch=%llu source=%p current_epoch=%llu current_source=%p",
			static_cast<unsigned long long>(captureRunToken),
			source,
			static_cast<unsigned long long>(
				m_captureVideoStateSourceEpoch),
			m_captureVideoStateSource);
		return;
	}

	const CaptureVideoStateChangeClass changeClass =
		ClassifyCaptureVideoStateChange(
			m_lastPublishedValidCaptureVideoState,
			*videoState);
	if (videoState->valid)
		m_lastPublishedValidCaptureVideoState = videoState;
	m_latestCaptureVideoStateChangeClass = changeClass;
	const RendererIngressState::CaptureSequenceSnapshot beforePublication =
		m_rendererIngressState->CaptureSequences();
	const bool materialStateAcknowledgementPending =
		beforePublication.required != beforePublication.acknowledged;
	const bool retainRendererIngress =
		CaptureStateChangeMayRetainRendererIngress(
			changeClass, materialStateAcknowledgementPending);
	const std::chrono::steady_clock::time_point ingressStart =
		std::chrono::steady_clock::now();
	const uint64_t notificationSequence =
		m_rendererIngressState->PublishCaptureSequence(
			retainRendererIngress ?
				RendererIngressState::CaptureSequencePublication::
					RetainCurrentRendererState :
				RendererIngressState::CaptureSequencePublication::
					RequiresRendererAcknowledgement);
	const uint64_t ingressPublicationUs = static_cast<uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(
			std::chrono::steady_clock::now() - ingressStart).count());
	std::unique_ptr<CaptureVideoStateNotification> notification(
		new CaptureVideoStateNotification());
	notification->source = source;
	notification->state = videoState;
	notification->captureEpoch = captureRunToken;
	notification->sequence = notificationSequence;
	notification->ingressPublicationUs = ingressPublicationUs;
	notification->retainedRendererIngress = retainRendererIngress;
	notification->changeClass = changeClass;
	notification->captureFrameCounter = source->VideoFrameCapturedCount();
	notification->publicationTime = ingressStart;
	if (DebugLog::IsEnhancedLoggingEnabled())
	{
		DebugLog::Log(
			"Capture video-state publication: sequence=%llu change_class=%s "
			"ingress=%s capture_counter=%llu publication_us=%llu "
			"material_ack_pending=%d",
			static_cast<unsigned long long>(notificationSequence),
			ToString(changeClass),
			retainRendererIngress ? "retained" : "gated",
			static_cast<unsigned long long>(notification->captureFrameCounter),
			static_cast<unsigned long long>(ingressPublicationUs),
			materialStateAcknowledgementPending ? 1 : 0);
	}
	if (!PostMessage(
		WM_MESSAGE_CAPTURE_DEVICE_VIDEO_STATE_CHANGE,
		reinterpret_cast<WPARAM>(notification.get()),
		0))
	{
		DebugLog::Log(
			"Capture video-state notification post failed: sequence=%llu "
			"action=fail-closed",
			static_cast<unsigned long long>(notificationSequence));
		return;
	}
	notification.release();
}


void CVideoProcessorDlg::OnCaptureDeviceVideoFrame(
	ACaptureDevice* source,
	CaptureRunToken captureRunToken,
	VideoFrame& videoFrame)
{
	// WARNING: Most likely to be called from some internal capture card thread!

	RendererIngressState::Lease ingressLease;
	RendererIngressState::CaptureSequenceSnapshot rejectedSnapshot;
	CaptureVideoStateChangeClass latestChangeClass =
		CaptureVideoStateChangeClass::Initial;
	uint64_t rejectedFrameOrdinal = 0;
	uint64_t rejectedSinceRecovery = 0;
	uint64_t recoveredRejectedFrameCount = 0;
	uint64_t recoveredFirstFrameCounter = 0;
	uint64_t recoveredLastFrameCounter = 0;
	uint64_t recoveredTotalRejectedFrameCount = 0;
	{
		std::lock_guard<std::mutex> sourceLock(
			m_captureVideoStateNotificationMutex);
		if (source != m_captureVideoStateSource ||
			captureRunToken != m_captureVideoStateSourceEpoch)
			return;
		ingressLease = m_rendererIngressState->TryAcquire();
		if (!ingressLease)
		{
			rejectedSnapshot = m_rendererIngressState->CaptureSequences();
			latestChangeClass = m_latestCaptureVideoStateChangeClass;
			rejectedFrameOrdinal = ++m_captureIngressRejectedFrameCount;
			rejectedSinceRecovery = ++m_captureIngressRejectedSinceRecovery;
			if (rejectedSinceRecovery == 1)
				m_captureIngressFirstRejectedFrameCounter =
					videoFrame.GetCounter();
			m_captureIngressLastRejectedFrameCounter = videoFrame.GetCounter();
		}
		else if (m_captureIngressRejectedSinceRecovery != 0)
		{
			recoveredRejectedFrameCount =
				m_captureIngressRejectedSinceRecovery;
			recoveredFirstFrameCounter =
				m_captureIngressFirstRejectedFrameCounter;
			recoveredLastFrameCounter =
				m_captureIngressLastRejectedFrameCounter;
			recoveredTotalRejectedFrameCount =
				m_captureIngressRejectedFrameCount;
			m_captureIngressRejectedSinceRecovery = 0;
			m_captureIngressFirstRejectedFrameCounter = 0;
			m_captureIngressLastRejectedFrameCounter = 0;
		}
	}
	if (!ingressLease)
	{
		// Keep diagnostics sparse on this timing-sensitive callback: log the
		// first rejection and powers of two, then summarize when delivery resumes.
		const bool shouldLogRejectedFrame =
			rejectedSinceRecovery != 0 &&
			(rejectedSinceRecovery & (rejectedSinceRecovery - 1)) == 0;
		if (shouldLogRejectedFrame && DebugLog::IsEnhancedLoggingEnabled())
		{
			DebugLog::Log(
				"Capture frame ingress rejected: ordinal=%llu streak=%llu counter=%llu "
				"timing_timestamp=%lld capture_timestamp=%lld reason=%s "
				"latest_change_class=%s published=%llu required=%llu "
				"acknowledged=%llu admission=%d",
				static_cast<unsigned long long>(rejectedFrameOrdinal),
				static_cast<unsigned long long>(rejectedSinceRecovery),
				static_cast<unsigned long long>(videoFrame.GetCounter()),
				static_cast<long long>(videoFrame.GetTimingTimestamp()),
				static_cast<long long>(videoFrame.GetCaptureTimingTimestamp()),
				rejectedSnapshot.admissionOpen ? "awaiting-state-ack" :
					"admission-closed",
				ToString(latestChangeClass),
				static_cast<unsigned long long>(rejectedSnapshot.published),
				static_cast<unsigned long long>(rejectedSnapshot.required),
				static_cast<unsigned long long>(rejectedSnapshot.acknowledged),
				rejectedSnapshot.admissionOpen ? 1 : 0);
		}
		return;
	}
	if (recoveredRejectedFrameCount != 0 &&
		DebugLog::IsEnhancedLoggingEnabled())
	{
		DebugLog::Log(
			"Capture frame ingress recovered: rejected=%llu "
			"first_counter=%llu last_counter=%llu total_rejected=%llu",
			static_cast<unsigned long long>(recoveredRejectedFrameCount),
			static_cast<unsigned long long>(recoveredFirstFrameCounter),
			static_cast<unsigned long long>(recoveredLastFrameCounter),
			static_cast<unsigned long long>(
				recoveredTotalRejectedFrameCount));
	}

	const std::shared_ptr<IVideoRenderer> renderer =
		std::atomic_load_explicit(
			&m_videoRenderer, std::memory_order_acquire);
	if (!renderer)
		return;

	assert(m_captureDevice);
	assert(m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING);
	assert(m_rendererState == RendererState::RENDERSTATE_RENDERING);

	renderer->OnVideoFrame(videoFrame);
	if (renderer->HasPresentedLiveFrame() &&
		!m_transitionRevealPosted.exchange(
			true, std::memory_order_acq_rel))
	{
		PostMessage(
			WM_MESSAGE_RENDERER_LIVE_FRAME,
			static_cast<WPARAM>(
				m_rendererGeneration.load(std::memory_order_acquire)),
			0);
	}
}


void CVideoProcessorDlg::OnCaptureDeviceError(const CString& error)
{
	// WARNING: Most likely to be called from some internal capture card thread!

	CString* postedError = new CString(error);

	PostMessage(
		WM_MESSAGE_CAPTURE_DEVICE_ERROR,
		(WPARAM)postedError,
		0);
}


void CVideoProcessorDlg::OnRendererState(
	RendererState rendererState, uint32_t rendererGeneration)
{
	// Will be called synchronous as a response to our calls and hence does
	// not need posting messages, we still do so to keep the pattern.

	PostMessage(
		WM_MESSAGE_RENDERER_STATE_CHANGE,
		rendererState,
		static_cast<LPARAM>(rendererGeneration));
}


void CVideoProcessorDlg::OnRendererDetailString(
	const CString& details, uint32_t rendererGeneration)
{
	// Will be called synchronous as a response to our calls and hence does
	// not need posting messages, we still do so to keep the pattern.

	CString* pDetailString = new CString(details);

	PostMessage(
		WM_MESSAGE_RENDERER_DETAIL_STRING,
		(WPARAM)pDetailString,
		static_cast<LPARAM>(rendererGeneration));
}


void CVideoProcessorDlg::OnRendererGraphEvent(
	long eventCode, uint32_t rendererGeneration)
{
	PostMessage(
		WM_MESSAGE_RENDERER_GRAPH_EVENT,
		static_cast<WPARAM>(eventCode),
		static_cast<LPARAM>(rendererGeneration));
}


void CVideoProcessorDlg::OnSourceAspect(const DetectedPictureAspect& reading,
	uint32_t rendererGeneration)
{
	auto message = std::make_unique<RendererActionEventMessage>();
	message->event = "source.aspect.changed";
	message->sourceAspect = reading;
	message->rendererGeneration = rendererGeneration;
	if (PostMessage(WM_MESSAGE_RENDERER_ACTION_EVENT,
		reinterpret_cast<WPARAM>(message.get()), 0))
		message.release();
}

void CVideoProcessorDlg::OnRendererActionEvent(const char* event,
	double actualRefreshRate, double requestedRefreshRate,
	double previousRefreshRate, uint32_t rendererGeneration)
{
	auto message = std::make_unique<RendererActionEventMessage>();
	message->event = event ? event : "";
	message->actualRefreshRate = actualRefreshRate;
	message->requestedRefreshRate = requestedRefreshRate;
	message->previousRefreshRate = previousRefreshRate;
	message->rendererGeneration = rendererGeneration;
	if (PostMessage(WM_MESSAGE_RENDERER_ACTION_EVENT,
		reinterpret_cast<WPARAM>(message.get()), 0))
		message.release();
}



bool CVideoProcessorDlg::CanContinueRefreshHandoff()
{
    const bool fixed = m_refreshHandoffReason == RefreshHandoffReason::FixedResync;
    if (m_wantToTerminate || (!fixed && m_fullscreenMonitorName.IsEmpty())) return false;
    const auto monitors = DisplayMonitorInventory::Enumerate();
    const auto* target = DisplayMonitorInventory::Resolve(monitors, m_fullscreenMonitorName.GetString());
    const bool sameCapture = m_captureDevice && m_desiredCaptureDevice.IsEqualObject(m_captureDevice) &&
        m_currentCaptureInputId == m_desiredCaptureInputId;
    const bool sameRenderer = !m_activeRendererIsDirectShow &&
        m_activeRendererSelectorIndex == m_rendererCombo.GetCurSel() + 1;
    const bool leaving = m_wantToTerminate || m_wantToRestartCapture || m_queueLaunchContractTerminalFailure ||
        m_rendererState == RendererState::RENDERSTATE_FAILED;
    if (fixed)
    {
        // HDMI timing and validity can change during a resync. Keep the same
        // capture run and fullscreen output. The renderer also checks the
        // physical display path before accepting the previous owner's mode.
        if (!sameCapture || !sameRenderer || leaving || m_alphaHostTransitionPending ||
            m_captureDeviceState != CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING ||
            !m_rendererFullscreenCheck.GetCheck() || !m_fullScreenVideoWindow ||
            m_fullscreenModeChangePending || m_fullscreenRetargetPending ||
            m_rendererTargetHwnd != m_fullScreenVideoWindow->GetHWND() || !::IsWindow(m_rendererTargetHwnd) ||
            videoProcessorApp.OwnsDisplayTopology() || !m_refreshOutputMonitor ||
            m_refreshOutputName.CompareNoCase(m_fullscreenMonitorName) != 0 ||
            (!m_refreshOutputName.IsEmpty() && (!target || target->handle != m_refreshOutputMonitor)) ||
            MonitorFromWindow(m_rendererTargetHwnd, MONITOR_DEFAULTTONULL) != m_refreshOutputMonitor)
            return false;
        std::lock_guard<std::mutex> sourceLock(m_captureVideoStateNotificationMutex);
        return m_refreshCaptureEpoch && m_refreshCaptureEpoch == m_captureVideoStateSourceEpoch &&
            m_captureVideoStateSource == m_captureDevice.p;
    }
    const auto previewMonitor = DisplayWindowGeometry::PreviewMonitor(m_windowedVideoWindow.GetSafeHwnd());
    const bool separate = target && previewMonitor &&
        previewMonitor != target->handle && !videoProcessorApp.OwnsDisplayTopology();
    const bool sameInput = sameCapture && m_captureDeviceVideoState && m_captureDeviceVideoState->valid &&
        m_refreshCaptureSequence && m_refreshCaptureSequence == m_rendererIngressState->LatestCaptureSequence();
    return IsTemporaryDisplayHandoff(m_alphaHostTransitionPending, separate, sameInput, sameRenderer, leaving);
}

void CVideoProcessorDlg::RestorePendingRefresh()
{
    // The previous worker already released the swapchain. A close or input
    // change can still arrive before the new renderer is built.
    DebugLog::Log("VP refresh handoff cancelled: scheduling original display restore");
    m_retiringRendererName = m_activeRendererName;
    m_retiringRendererGeneration = m_rendererGeneration.load(std::memory_order_acquire);
    m_rendererRetirementPending = true;
    ++m_rendererRetirementToken;
    if (!m_rendererRetirementService.Retire(std::move(m_refreshHandoff),
        m_rendererRetirementToken, GetSafeHwnd(), WM_MESSAGE_RENDERER_RETIRED,
        m_wantToTerminate ? RendererRetirementService::Purpose::ApplicationShutdown :
            RendererRetirementService::Purpose::ReplacementHandoff))
        throw std::runtime_error("Renderer retirement service is closed");
}

void CVideoProcessorDlg::UpdateState()
{
	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::UpdateState()")));
	if (m_rendererRetirementPending)
	{
		TryFinalizeRendererRetirement(
			m_rendererRetirementToken, "state-reconciliation");
	}
	if (m_rendererRetirementPending)
	{
		DbgLog((LOG_TRACE, 1,
			TEXT("CVideoProcessorDlg::UpdateState(): waiting for renderer retirement")));
		return;
	}
#if defined(_WIN64)
    if (m_refreshHandoff && !m_rendererConstructionActive)
    {
        // Read worker-owned state only after consuming its completion.
        auto& previous = static_cast<LibplaceboPluginVideoRenderer&>(*m_refreshHandoff);
        if (!previous.HasRefreshHandoff())
            m_refreshHandoff.reset();
        else if (!CanContinueRefreshHandoff())
        {
            RestorePendingRefresh();
            return;
        }
    }
#endif
	if (m_failedRendererRetirement)
	{
		if (m_shutdownRendererRetirementBlocked)
			return;
		const ULONGLONG now = GetTickCount64();
		if (now < m_failedRendererRetirementNextRetryTick)
			return;

		m_rendererRetirementPending = true;
		m_rendererRetirementRetryActive = true;
		const RendererRetirementService::Purpose purpose =
			m_wantToTerminate
				? RendererRetirementService::Purpose::ApplicationShutdown
				: RendererRetirementService::Purpose::ReplacementHandoff;
		// Application shutdown continues the same terminal retirement operation.
		// Do not manufacture a new token on every failed restoration attempt.
		if (!m_wantToTerminate)
			m_rendererRetirementToken++;
		m_rendererRetirementWaitLoggedToken = 0;
		if (m_wantToTerminate)
		{
			DebugLog::Log(
				"Renderer shutdown retirement finalization queued: "
				"generation=%u token=%llu purpose=application-shutdown "
				"policy=single-attempt-release",
				m_rendererGeneration.load(std::memory_order_acquire),
				static_cast<unsigned long long>(m_rendererRetirementToken));
		}
		else
		{
			DebugLog::Log(
				"Renderer handoff restoration retry queued: generation=%u token=%llu",
				m_rendererGeneration.load(std::memory_order_acquire),
				static_cast<unsigned long long>(m_rendererRetirementToken));
		}
		const bool queued = m_rendererRetirementService.Retire(
			std::move(m_failedRendererRetirement), m_rendererRetirementToken,
			GetSafeHwnd(), WM_MESSAGE_RENDERER_RETIRED, purpose);
		if (!queued)
			throw std::runtime_error("Renderer retirement retry service is closed");
		return;
	}
	if (m_rendererConstructionActive)
	{
		DbgLog((LOG_TRACE, 1,
			TEXT("CVideoProcessorDlg::UpdateState(): waiting for renderer construction")));
		return;
	}

	// Want to change cards or want to restart capture
	if (!m_desiredCaptureDevice.IsEqualObject(m_captureDevice) ||
		m_wantToRestartCapture)
	{
		m_captureInputCombo.EnableWindow(FALSE);

		// Have a render and it's rendering, stop it
		if (m_videoRenderer &&
			m_rendererState == RendererState::RENDERSTATE_RENDERING)
		{
			RenderStop();
			return;
		}

		// Waiting for render to go away
		// (This has to come before stopping the capture as the renderer might be
		//  using the capture card as a clock.)
		if (m_videoRenderer)
			return;

		// Have a capture and it's capturing, stop it
		if (m_captureDevice &&
			m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING)
		{
			CaptureStop();
			return;
		}

		// If capture device is stopped we're happy to remove it
		if (m_captureDevice && m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_READY)
			CaptureRemove();

		// We're waiting for the capture device to go away
		if (m_captureDevice)
			return;

		// If this came from a desire to restart the capture, that ends now
		if (m_wantToRestartCapture)
			m_wantToRestartCapture = false;

		// From this point on we should be clean, set up new card if so desired
		assert(!m_videoRenderer);
		assert(!m_captureDevice);
		assert(!m_wantToRestartCapture);
		assert(m_rendererState == RendererState::RENDERSTATE_UNKNOWN ||
			   m_rendererState == RendererState::RENDERSTATE_FAILED);
		assert(m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_UNKNOWN);

		if (m_desiredCaptureDevice)
		{
			m_captureDevice = m_desiredCaptureDevice;
			m_captureDevice->SetCallbackHandler(this);
			m_captureDevice->SetFrameOffsetMs(GetTimingClockFrameOffsetMs());

			RefreshInputConnectionCombo();

			m_captureInputCombo.EnableWindow(TRUE);
		}
	}

	// Capture card gone, but still have renderer, can't live for much longer
	if (!m_captureDevice && m_videoRenderer)
	{
		assert(m_rendererState != RendererState::RENDERSTATE_RENDERING);
		return;
	}

	// If we want to terminate at this point we should be good to do so
	if (m_wantToTerminate)
	{
		DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::UpdateState(): - Want to terminate")));

		assert(!m_captureDevice);
		assert(!m_desiredCaptureDevice);
		assert(!m_videoRenderer);
		assert(m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_UNKNOWN);
		assert(
			m_rendererState == RendererState::RENDERSTATE_UNKNOWN ||
			m_rendererState == RendererState::RENDERSTATE_FAILED ||
			m_rendererState == RendererState::RENDERSTATE_STOPPED);

		CloseOwnedTopLevelWindowsForShutdown();
		CDialog::EndDialog(S_OK);
		return;
	}

	// If we don't have a capture card here we we don't want to.
	if (!m_captureDevice)
	{
		assert(!m_desiredCaptureDevice);
		return;
	}

	assert(m_desiredCaptureDevice == m_captureDevice);

	// Capture device still starting up
	if (m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_UNKNOWN)
		return;

	assert(m_captureDeviceState != CaptureDeviceState::CAPTUREDEVICESTATE_UNKNOWN);

	// Have the right capture device, but want different input
	if (m_desiredCaptureInputId != INVALID_CAPTURE_INPUT_ID &&
		m_desiredCaptureInputId != m_currentCaptureInputId)
	{
		// Have a render and it's rendering, stop it
		if (m_videoRenderer &&
			m_rendererState == RendererState::RENDERSTATE_RENDERING)
		{
			RenderStop();
			return;
		}

		// Waiting for render to go away
		// (This has to come before stopping the capture as the renderer might be
		//  using the capture card as a clock.)
		if (m_videoRenderer)
			return;

		// Have a capture and it's capturing, stop it
		if (m_captureDevice &&
			m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING)
		{
			CaptureStop();
			return;
		}

		// Waiting for the capture to be stopped
		if (m_captureDeviceState != CaptureDeviceState::CAPTUREDEVICESTATE_READY)
			return;

		// From this point on we should be clean, set up new card
		assert(!m_videoRenderer);
		assert(m_rendererState == RendererState::RENDERSTATE_UNKNOWN);
		assert(m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_READY);

		m_captureDevice->SetCaptureInput(m_desiredCaptureInputId);
		m_currentCaptureInputId = m_desiredCaptureInputId;

		CaptureStart();
		return;
	}

	// Have the right card and the right input
	assert(m_captureDevice);
	assert(m_desiredCaptureDevice == m_captureDevice);
	assert(m_desiredCaptureInputId == m_currentCaptureInputId);

	// Only continue if we're actually capturing
	if (m_captureDeviceState != CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING)
		return;

	//
	// Capture is good from here on out
	//

	// No render, start one if the current state is not failed and we have a valid video state
	if (!m_videoRenderer)
	{
		if (m_fullScreenVideoWindow &&
			!IsWindow(m_fullScreenVideoWindow->GetHWND()))
		{
			DebugLog::Log(
				"Fullscreen host is invalid after renderer teardown; recreating it");
			FullScreenVideoWindowDestroy();
		}
		if (!m_rendererRetirementPending &&
			m_fullscreenModeChangePending)
		{
			if (m_fullScreenVideoWindow)
				FullScreenVideoWindowDestroy();
			m_fullscreenModeChangePending = false;
		}
		// If we still have a full screen window and don't want to be full screen anymore clean it up
		if (!m_rendererFullscreenCheck.GetCheck() && m_fullScreenVideoWindow &&
			!m_preserveFullscreenHostForProfileRestart)
		{
			FullScreenVideoWindowDestroy();
			videoProcessorApp.RestoreDisplayTopology("fullscreen-off");
		}

		// If the renderer failed we don't auto-start it again but wait for something to happen
		if (m_rendererState == RendererState::RENDERSTATE_FAILED)
		{
			if (!m_queueLaunchContractTerminalFailure)
				videoProcessorApp.RestoreDisplayTopology(
					"renderer-start-failure");
			return;
		}

		if (m_appliedCaptureVideoStateNotificationSequence !=
			m_rendererIngressState->LatestCaptureSequence())
		{
			return;
		}
		// Persistent libplacebo entries are consumed opportunistically. Never
		// delay renderer construction for an exhaustive synthetic matrix; live
		// playback compiles only the shader it actually requires.
		if (m_captureDeviceVideoState &&
			m_captureDeviceVideoState->valid)
			RenderStart();

		return;
	}

	assert(m_videoRenderer);

	// If we have a renderer but the video state is invalid stop if rendering
	if (m_rendererState == RendererState::RENDERSTATE_RENDERING &&
		(!m_captureDeviceVideoState ||
	  	 !m_captureDeviceVideoState->valid))
	{
		DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::UpdateState(): - Stopping renderering because of invalid capture video state")));

		RenderStop();
		return;
	}

	// Somebody wants to restart rendering
	if (m_rendererState == RendererState::RENDERSTATE_RENDERING &&
		m_wantToRestartRenderer)
	{
		DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::UpdateState(): - Asked to restart renderer")));

		if (RendererResetOperationInProgress())
		{
			// Keep the intent latched. Reset completion calls UpdateState again,
			// at which point teardown can safely begin.
			RenderStop();
			return;
		}
		if (m_alphaHostTransitionPending && !m_activeRendererIsDirectShow)
		{
			CString shaderStatus;
			m_videoRenderer->GetRenderStallStatus(shaderStatus);
			if (shaderStatus == TEXT("Preparing shaders..."))
			{
				// Keep the current HWND and ingress active until compilation
				// no longer holds up retirement. The shader timer retries
				// the restart with the latest requested fullscreen state.
				return;
			}
		}
		m_wantToRestartRenderer = false;
		RenderStop();
		return;
	}

	// We have a renderer and a valid video state, relax and enjoy the show
	assert(m_captureDeviceVideoState);
	//assert(m_captureDeviceVideoState->valid);

	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::UpdateState(): - No changes")));
}

//
// Helpers
//

int CVideoProcessorDlg::CalculateAutoFrameOffset() {
    // DirectShow Auto is the shared 90-ms default, independent of capture mode.
    // The built-in renderer presents from its own FIFO, without timestamp delay.
    return ConfigurationLiveApply::AutomaticFrameOffsetMs(IsAlphaRendererSelected());
}

void CVideoProcessorDlg::OnSelectCaptureDevice(UINT nID)
{
	int deviceIndex = nID - ID_COMMAND_CAPTURE_1 + 1; // Convert ID to device number
	SelectCaptureDevice(deviceIndex);
}

void CVideoProcessorDlg::SelectCaptureDevice(int n)
{
	std::vector<std::wstring> deviceNames;
	const int itemCount = m_captureDeviceCombo.GetCount();
	for (int i = 0; i < itemCount; ++i)
	{
		CString itemText;
		m_captureDeviceCombo.GetLBText(i, itemText);
		deviceNames.emplace_back((LPCWSTR)itemText);
	}

	const int index = DeckLinkShortcutIndex(deviceNames, n);
	if (index < 0)
	{
		DebugLog::Log("Capture shortcut %d: no matching DeckLink input; selection unchanged", n);
		return;
	}
	m_captureDeviceCombo.SetCurSel(index);
	OnCaptureDeviceSelected();
}

void CVideoProcessorDlg::SelectCaptureDevice(CString& captureDeviceName)
{
	int initialDeviceSelection = 0;
	bool found = false;

	std::wregex pattern;
	try
	{
		pattern = std::wregex((LPCWSTR)captureDeviceName, std::regex_constants::icase);
	}
	catch (const std::regex_error&)
	{
		// If regex is invalid, fall back to substring search
		pattern = std::wregex(L".*"); // Match anything
	}

	int itemCount = m_captureDeviceCombo.GetCount();
	for (int i = 0; i < itemCount; ++i)
	{
		CString itemText;
		m_captureDeviceCombo.GetLBText(i, itemText);

		std::wstring witem((LPCWSTR)itemText);
		if (std::regex_search(witem, pattern))
		{
			initialDeviceSelection = i;
			found = true;
			break; // Stop at first match, or keep going to find best
		}
	}

	m_captureDeviceCombo.SetCurSel(initialDeviceSelection);
	OnCaptureDeviceSelected();
}


void CVideoProcessorDlg::RefreshCaptureDeviceList()
{
	// Rebuild combo box with all devices which can capture
	m_captureDeviceCombo.ResetContent();

	// Convert set to vector for sorting
	std::vector<ACaptureDeviceComPtr> sortedDevices(m_captureDevices.begin(), m_captureDevices.end());

	// Sort devices by name
	std::sort(sortedDevices.begin(), sortedDevices.end(),
		[](const ACaptureDeviceComPtr& a, const ACaptureDeviceComPtr& b) {
			return wcscmp(a->GetName(), b->GetName()) < 0;
		});

	for (auto& captureDevice : sortedDevices)
	{
		if (!captureDevice->CanCapture())
			continue;

		const int index = m_captureDeviceCombo.AddString(captureDevice->GetName());
		m_captureDeviceCombo.SetItemDataPtr(index, (void*)captureDevice.p);

		// Retain selected device even if combo box position has changed
		if (captureDevice == m_captureDevice)
			m_captureDeviceCombo.SetCurSel(index);
	}

	if (m_captureDeviceCombo.GetCount() > 0)
	{
		m_captureDeviceCombo.EnableWindow(TRUE);

		// Discovery is asynchronous. Do not start the first card that happens
		// to arrive while waiting for the configured card; otherwise a later
		// matching device can never replace the already-active default.
		if (m_initialCaptureDevice.GetLength() > 0)
		{
			int configuredDeviceSelection = CB_ERR;
			for (int deviceIndex = 0; deviceIndex < m_captureDeviceCombo.GetCount(); ++deviceIndex)
			{
				CString deviceName;
				m_captureDeviceCombo.GetLBText(deviceIndex, deviceName);
				if (deviceName.CompareNoCase(m_initialCaptureDevice) == 0)
				{
					configuredDeviceSelection = deviceIndex;
					break;
				}
			}

			if (configuredDeviceSelection == CB_ERR)
				return;

			if (m_captureDeviceCombo.GetCurSel() != configuredDeviceSelection)
			{
				DEBUGLOG("Selecting configured capture device: %s", CStringA(m_initialCaptureDevice).GetString());
				m_captureDeviceCombo.SetCurSel(configuredDeviceSelection);
				OnCaptureDeviceSelected();
			}
			return;
		}

		// No configured device: select the first capture device if none is selected yet.
		if (m_captureDeviceCombo.GetCurSel() == CB_ERR)
		{
			m_captureDeviceCombo.SetCurSel(0);
			OnCaptureDeviceSelected();
		}
	}
	else
	{
		m_captureDeviceCombo.EnableWindow(FALSE);

		if (m_captureDevice)
		{
			m_desiredCaptureDevice = nullptr;
			UpdateState();
		}
	}
}

void CVideoProcessorDlg::RefreshInputConnectionCombo()
{
	assert(m_captureDevice);

	const CaptureInputs captureInputs = m_captureDevice->SupportedCaptureInputs();
	const CaptureInputId currentCaptureInputId = m_captureDevice->CurrentCaptureInputId();

	m_captureInputCombo.ResetContent();

	int index;
	for (auto& captureInput : captureInputs)
	{
		index = m_captureInputCombo.AddString(captureInput.name);
		m_captureInputCombo.SetItemData(index, captureInput.id);
	}

	// An explicit startup connection takes precedence over the device's current
	// preference. This selects a connection type (HDMI/SDI/etc.), not a port;
	// multi-port DeckLink devices expose each port in the capture-device list.
	if (!m_initialCaptureInput.IsEmpty())
	{
		for (int i = 0; i < m_captureInputCombo.GetCount(); ++i)
		{
			CString name;
			m_captureInputCombo.GetLBText(i, name);
			if (name.CompareNoCase(m_initialCaptureInput) == 0)
			{
				m_captureInputCombo.SetCurSel(i);
				OnCaptureInputSelected();
				return;
			}
		}
		DEBUGLOG("Configured capture input connection is unavailable for %s: %s",
			m_captureDevice->GetName().GetString(), m_initialCaptureInput.GetString());
	}

	// If we're in a known state keep the device's current selection.
	if (m_captureDeviceState != CaptureDeviceState::CAPTUREDEVICESTATE_UNKNOWN)
		for (const auto& captureInput : captureInputs)
			if (captureInput.id == currentCaptureInputId)
			{
				for (int i = 0; i < m_captureInputCombo.GetCount(); ++i)
					if (static_cast<CaptureInputId>(m_captureInputCombo.GetItemData(i)) ==
						currentCaptureInputId)
					{
						m_captureInputCombo.SetCurSel(i);
						OnCaptureInputSelected();
						break;
					}
				break;
			}

	// If no input connection has been selected, select first index
	if (m_captureInputCombo.GetCount() > 0)
	{
		index = m_captureInputCombo.GetCurSel();

		// Nothing selected yet
		if (index == CB_ERR)
		{
			// Iterate all options
			bool found = false;
			for (int i = 0; i < m_captureInputCombo.GetCount(); i++)
			{
				const int n = m_captureInputCombo.GetLBTextLen(i);

				CString str;
				m_captureInputCombo.GetLBText(i, str.GetBuffer(n));
				str.ReleaseBuffer();

				if (str == TEXT("HDMI"))
				{
					m_captureInputCombo.SetCurSel(i);
					found = true;
					break;
				}
			}

			// Nothing found, just take first
			if(!found)
				m_captureInputCombo.SetCurSel(0);

			OnCaptureInputSelected();
		}
	}
}


void CVideoProcessorDlg::CaptureStart()
{
	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::CaptureStart()")));

	assert(m_captureDevice);
	assert(m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_READY);
	assert(!m_videoRenderer);
	assert(m_rendererState == RendererState::RENDERSTATE_UNKNOWN);

	m_startupPresentationRevealGate.BeginSession();

	// A new capture session is an initial lifecycle start, never a continuation
	// of a profile-only replacement from the preceding session.
	m_postRendererStartRequiresGraph = true;
	m_nextRendererIsRecoveryRecreation = false;
	m_directShowRecoveryRecreatedGeneration = 0;
	m_directShowRecoveryRecreationAttempted = false;
	m_directShowRecoveryRecreationCaptureSequence = 0;

	// Update internal state before call to StartCapture as that might be synchronous
	m_captureDeviceState = CaptureDeviceState::CAPTUREDEVICESTATE_STARTING;
	CaptureRunToken captureRunToken = 0;
	{
		std::lock_guard<std::mutex> sourceLock(
			m_captureVideoStateNotificationMutex);
		m_captureVideoStateSource = m_captureDevice.p;
		m_captureVideoStateSourceEpoch =
			++m_captureVideoStateNextEpoch;
		m_lastPublishedValidCaptureVideoState.Release();
		m_latestCaptureVideoStateChangeClass =
			CaptureVideoStateChangeClass::Initial;
		m_captureIngressRejectedFrameCount = 0;
		m_captureIngressRejectedSinceRecovery = 0;
		m_captureIngressFirstRejectedFrameCounter = 0;
		m_captureIngressLastRejectedFrameCounter = 0;
		captureRunToken = m_captureVideoStateSourceEpoch;
	}

    const int captureRendererIndex = m_rendererCombo.GetCurSel();
    const RendererId* captureRenderer = captureRendererIndex >= 0 ?
        reinterpret_cast<const RendererId*>(m_rendererCombo.GetItemData(captureRendererIndex)) : nullptr;
    m_captureDevice->SetNativeP210Capture(captureRenderer &&
        captureRenderer->backend == RendererBackend::LIBPLACEBO &&
        m_vpRendererVideoConversionOverride == VideoConversionOverride::VIDEOCONVERSION_NONE);
    m_captureDevice->SetRawRgbTunnelCapture(captureRenderer &&
        captureRenderer->backend == RendererBackend::LIBPLACEBO &&
        (m_profileDolbyVisionTunnelOverride >= 0 ?
            m_profileDolbyVisionTunnelOverride != 0 : m_enableDolbyVisionTunnel));
	m_captureDevice->StartCapture(captureRunToken);

	// Update GUI
	m_captureDeviceStateText.SetWindowText(TEXT("Starting"));
}


void CVideoProcessorDlg::CaptureStop()
{
	// Deferred capture state belongs only to the current capture run.
	KillTimer(TRANSIENT_INVALID_VIDEO_STATE_TIMER_ID);
	m_deferredInvalidCaptureVideoState.Release();
	m_invalidCaptureStateGrace.Reset();

	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::CaptureStop(): Begin")));

	assert(m_captureDevice);
	assert(m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING);
	assert(!m_videoRenderer);
	assert(m_rendererState == RendererState::RENDERSTATE_UNKNOWN ||
		   m_rendererState == RendererState::RENDERSTATE_FAILED);

	// Update internal state before call to StartCapture as that might be synchronous
	m_captureDeviceState = CaptureDeviceState::CAPTUREDEVICESTATE_STOPPING;
	{
		std::lock_guard<std::mutex> sourceLock(
			m_captureVideoStateNotificationMutex);
		m_captureVideoStateSource = nullptr;
		m_captureVideoStateSourceEpoch = 0;
		m_lastPublishedValidCaptureVideoState.Release();
		m_latestCaptureVideoStateChangeClass =
			CaptureVideoStateChangeClass::Initial;
	}

	DebugLog::Log(
		"Capture stop dispatch: phase=before-stop termination=%d renderer_retired=%d",
		m_wantToTerminate ? 1 : 0,
		(!m_videoRenderer && !m_rendererRetirementPending) ? 1 : 0);
	m_captureDevice->StopCapture();
	DebugLog::Log(
		"Capture stop dispatch: phase=after-stop termination=%d",
		m_wantToTerminate ? 1 : 0);

	m_captureDeviceVideoState = nullptr;
	if (ApplicationShutdownPolicy::MayFinalizeCaptureAfterStopReturns(
		m_wantToTerminate,
		!m_videoRenderer && !m_rendererRetirementPending))
	{
		// StopCapture completed synchronously. Do not make process termination
		// depend on the optional DeckLink busy-state notification that normally
		// advances CAPTURING -> READY during a live restart.
		m_captureDeviceState = CaptureDeviceState::CAPTUREDEVICESTATE_READY;
		CaptureGUIClear();
		CaptureRemove();
		DebugLog::Log(
			"Capture stop dispatch: phase=termination-finalized notification=not-required");
		UpdateState();
		return;
	}

	// Update GUI
	CaptureGUIClear();
	m_captureDeviceStateText.SetWindowText(TEXT("Stopping"));

	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::CaptureStop(): End")));
}


void CVideoProcessorDlg::CaptureRemove()
{
	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::CaptureRemove(): Begin")));

	assert(m_captureDevice);
	assert(m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_READY);
	assert(!m_videoRenderer);
	assert(m_rendererState == RendererState::RENDERSTATE_UNKNOWN ||
		   m_rendererState == RendererState::RENDERSTATE_FAILED);

	m_captureDeviceState = CaptureDeviceState::CAPTUREDEVICESTATE_UNKNOWN;
	{
		std::lock_guard<std::mutex> sourceLock(
			m_captureVideoStateNotificationMutex);
		m_captureVideoStateSource = nullptr;
		m_captureVideoStateSourceEpoch = 0;
		m_lastPublishedValidCaptureVideoState.Release();
		m_latestCaptureVideoStateChangeClass =
			CaptureVideoStateChangeClass::Initial;
	}
	m_captureDevice->SetCallbackHandler(nullptr);
	m_captureDevice.Release();
	m_captureDevice = nullptr;

	m_desiredCaptureInputId = INVALID_CAPTURE_INPUT_ID;
	m_currentCaptureInputId = INVALID_CAPTURE_INPUT_ID;

	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::CaptureRemove(): End")));
}


void CVideoProcessorDlg::CaptureGUIClear()
{
	// Capture device group
	m_captureDeviceStateText.SetWindowText(TEXT(""));
	m_captureDeviceOtherList.ResetContent();

	// Input group
	m_inputLockedText.SetWindowText(TEXT(""));
	m_inputDisplayModeText.SetWindowText(TEXT("")) ;

	// Other
	m_captureDeviceOtherList.ResetContent();

	// Timing clock
	m_timingClockDescriptionText.SetWindowText(TEXT("")) ;

	// HDR colorSpace group
	m_hdrColorspaceREdit.SetWindowText(TEXT(""));
	m_hdrColorspaceGEdit.SetWindowText(TEXT(""));
	m_hdrColorspaceBEdit.SetWindowText(TEXT(""));
	m_hdrColorspaceWPEdit.SetWindowText(TEXT("")) ;

	// HDR Lumiance group
	m_hdrLuminanceMaxCll.SetWindowText(TEXT(""));
	m_hdrLuminanceMaxFall.SetWindowText(TEXT(""));
	m_hdrLuminanceMasterMin.SetWindowText(TEXT(""));
	m_hdrLuminanceMasterMax.SetWindowText(TEXT("")) ;

	// CIE1931 graph
	m_colorspaceCie1931xy.SetColorSpace(ColorSpace::UNKNOWN);
	m_colorspaceCie1931xy.SetHDRData(nullptr);
}


void CVideoProcessorDlg::RenderStart()
{
	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::RenderStart(): Begin")));
	m_freshRendererProfileConstruction = false;
	m_freshRendererProfileRendererGeneration = 0;
	m_freshRendererProfileSnapshotGeneration = 0;
	m_freshRendererProfileName.clear();
	if (m_activeOutputSweepSummaryVisible && !m_activeOutputSweepRunning)
		ClearActiveOutputSweepSummary("renderer-rebuild");
	// Stage even the first construction: renderer-owned input policy cannot be
	// represented by the legacy shared command-line defaults alone.
	const bool firstRendererConstruction =
		m_rendererGeneration.load(std::memory_order_acquire) == 0;
	if (!m_stagedConfiguration &&
		!StageSavedConfiguration("renderer-lifecycle", true))
	{
		RestoreAcceptedRendererSelectionAfterReloadFailure();
	}
	if (m_stagedConfiguration)
	{
		DebugLog::Log(
			"Renderer restart beginning: configuration=%s publication=pending",
			m_stagedConfigurationIdentity.c_str());
		PublishStagedConfiguration(true);
	}
	else
	{
		DebugLog::Log(
			"Renderer restart beginning: configuration=last-known-good publication=retained");
	}
	if (ConfigurationLiveApply::ShouldConsumeRestartForFreshRenderer(
			m_videoRenderer != nullptr, m_wantToRestartRenderer))
	{
		DebugLog::Log(
			"Renderer restart intent consumed by fresh construction: first_construction=%d",
			firstRendererConstruction ? 1 : 0);
		m_wantToRestartRenderer = false;
	}

	// Configuration staging can perform bounded file retries and renderer-rule
	// discovery. A capture callback may publish a newer source generation while
	// that UI-thread work is in progress. Never build a graph from the stale
	// state that passed UpdateState's earlier check; the posted latest-state
	// notification will call UpdateState and retry this start.
	const uint64_t latestCaptureSequence =
		m_rendererIngressState->LatestCaptureSequence();
	if (!ConfigurationLiveApply::
		MayConstructRendererAfterConfigurationBoundary(
			m_appliedCaptureVideoStateNotificationSequence,
			latestCaptureSequence))
	{
		DebugLog::Log(
			"Renderer start deferred after configuration boundary: applied_sequence=%llu latest_sequence=%llu first_construction=%d action=wait-for-latest-state",
			static_cast<unsigned long long>(
				m_appliedCaptureVideoStateNotificationSequence),
			static_cast<unsigned long long>(latestCaptureSequence),
			firstRendererConstruction ? 1 : 0);
		return;
	}
	m_rendererCaptureVideoStateNotificationSequence =
		m_appliedCaptureVideoStateNotificationSequence;

	assert(!m_videoRenderer);
	assert(m_rendererState == RendererState::RENDERSTATE_UNKNOWN ||
		   m_rendererState == RendererState::RENDERSTATE_STOPPED);

	assert(m_captureDevice);
	assert(m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING);

	// Rebuild from the current raw capture metadata for every new graph. A
	// confirmed new-LLDV candidate remains effective across renderer-only
	// rebuilds (such as NLS aspect-ratio renegotiation); it is cleared only by
	// a subsequent capture-state update that no longer qualifies as LLDV.
	if (m_captureDeviceVideoState)
		BuildPushVideoState();

	int i;

	i = m_rendererCombo.GetCurSel();

	RendererId* selectedRenderer = i < 0 ? nullptr :
		reinterpret_cast<RendererId*>(m_rendererCombo.GetItemData(i));
#if defined(_WIN64)
    // A profile reload can redirect the target during RenderStart itself.
    if (m_refreshHandoff && (!selectedRenderer || selectedRenderer->backend != RendererBackend::LIBPLACEBO ||
        !static_cast<LibplaceboPluginVideoRenderer&>(*m_refreshHandoff).UsesScenePlugin(m_sceneAwareTimingCorrection) ||
        !CanContinueRefreshHandoff()))
    {
        RestorePendingRefresh();
        return;
    }
#endif
	if (!selectedRenderer) return;
	const CString previousRendererName = m_activeRendererName;
	const bool previousRendererWasDirectShow = m_activeRendererIsDirectShow;
	m_activeRendererName = selectedRenderer->name;
	m_activeRendererIsDirectShow =
		selectedRenderer->backend == RendererBackend::DIRECTSHOW;
	m_activeRendererSelectorIndex = i + 1;
	m_rendererSwitchTransitionPending = !previousRendererName.IsEmpty() &&
		previousRendererName.CompareNoCase(m_activeRendererName) != 0;
	if (m_rendererSwitchTransitionPending)
	{
		DebugLog::Log(
			"Transition reset detected: trigger=renderer-switch previous=%S "
			"next=%S state=awaiting-renderer-boundary delay=%d seconds "
			"action=existing-auto-reset-before-post-stall-telemetry",
			static_cast<LPCTSTR>(previousRendererName),
			static_cast<LPCTSTR>(m_activeRendererName),
			m_queueResetDelaySeconds);
	}
	m_alphaBackendHandoffPending = IsDirectShowToAlphaBackendHandoff(
		previousRendererWasDirectShow, m_activeRendererIsDirectShow);
	if (m_alphaBackendHandoffPending)
	{
		DebugLog::Log(
			"Alpha backend handoff requested: previous_renderer=%S "
			"next_renderer=%S state=fresh-start-pending",
			static_cast<LPCTSTR>(previousRendererName),
			static_cast<LPCTSTR>(m_activeRendererName));
	}
	const uint32_t rendererGeneration =
		m_rendererGeneration.fetch_add(1, std::memory_order_acq_rel) + 1;
	m_profileRuntime.ResetSourceAspect();
	const bool acceptedRendererDiffers = !m_acceptedRendererName.IsEmpty() &&
		m_acceptedRendererName.CompareNoCase(m_activeRendererName) != 0;
	m_rendererSwitchProfileReapplyGeneration =
		RendererGenerationGate::ArmPostSwapRuleReapply(
			acceptedRendererDiffers, rendererGeneration);
	if (m_rendererSwitchProfileReapplyGeneration != 0)
	{
		DebugLog::Log(
			"Post-swap profile rules reapply armed: accepted=%S successor=%S "
			"generation=%u state=awaiting-running",
			m_acceptedRendererName.GetString(), m_activeRendererName.GetString(),
			rendererGeneration);
	}
	const bool recoveryRecreation = m_nextRendererIsRecoveryRecreation;
	m_nextRendererIsRecoveryRecreation = false;
	m_directShowRecoveryRecreatedGeneration =
		recoveryRecreation ? rendererGeneration : 0;
	m_directShowGraphRecoveryAwaitingHealth = false;
	m_directShowGraphRecoveryWasRetarget = false;
	m_directShowRecoveryRebuildRequested = false;
	m_directShowGraphRecoveryGeneration = rendererGeneration;
	m_directShowGraphRecoveryEpoch = 0;
	m_directShowGraphRecoveryStartedTick = 0;
    // Window DPI awareness is fixed at creation. Recreate only when changing
    // between VP Renderer and a legacy child renderer, after retirement has
    // released the old host. Ordinary source/profile restarts retain the HWND.
    if (m_fullScreenVideoWindow &&
        m_fullScreenVideoWindow->UsesPhysicalCoordinates() != !m_activeRendererIsDirectShow)
    {
        FullScreenVideoWindowDestroy();
        m_preserveFullscreenHostForProfileRestart = false;
    }
	if (m_preserveFullscreenHostForProfileRestart &&
		m_fullScreenVideoWindow &&
		IsWindow(m_fullScreenVideoWindow->GetHWND()))
	{
		m_rendererTargetHwnd = m_fullScreenVideoWindow->GetHWND();
		DebugLog::Log(
			"Profile renderer rebuild: preserving fullscreen host hwnd=%p generation=%u",
			m_rendererTargetHwnd, rendererGeneration);
	}
	else
	{
		m_rendererTargetHwnd = GetRenderWindow();
	}
	m_preserveFullscreenHostForProfileRestart = false;
	++m_rendererTargetRevision;
	// On a cold start the OSD may not have sampled this output before
	// the renderer switches modes. Read the actual fullscreen target while
	// it is still in its original mode. Keep the last live rate on resync.
	if (!m_activeRendererIsDirectShow && m_fullScreenVideoWindow &&
		m_rendererTargetHwnd && m_rendererTargetHwnd == m_fullScreenVideoWindow->GetHWND() &&
		(firstRendererConstruction || m_lastTargetRefreshRateHz <= 0))
	{
		m_lastTargetRefreshRateHz = GetActiveTargetRefreshRate(m_rendererTargetHwnd);
		DebugLog::Log("VP fullscreen initial rate: generation=%u target=%p hz=%.6f",
			rendererGeneration, m_rendererTargetHwnd, m_lastTargetRefreshRateHz);
	}
	DebugLog::Log(
		"Renderer handoff audit: phase=successor-selected generation=%u "
		"renderer=%S backend=%s target=%p target_revision=%llu "
		"fullscreen_host=%p fullscreen_intent=%d previous_renderer=%S",
		rendererGeneration, static_cast<LPCTSTR>(m_activeRendererName),
		m_activeRendererIsDirectShow ? "directshow" : "vp-renderer",
		m_rendererTargetHwnd,
		static_cast<unsigned long long>(m_rendererTargetRevision),
		m_fullScreenVideoWindow ? m_fullScreenVideoWindow->GetHWND() : nullptr,
		m_rendererFullscreenCheck.GetCheck() ? 1 : 0,
		static_cast<LPCTSTR>(previousRendererName));
	m_transitionGeneration = rendererGeneration;
	if (m_rendererResetTransitionActive)
	{
		const RendererTransitionModel::Actions actions =
			m_rendererTransitionModel.ReplaceCoveredTarget(
				rendererGeneration, m_rendererTargetRevision);
		if (actions.empty() ||
			actions.front().type !=
				RendererTransitionActionType::RebindShieldTarget)
		{
			DEBUGLOG(
				"Renderer start cancelled: generation=%u "
				"failure=covered-target-rebind-rejected",
				rendererGeneration);
			return;
		}
	}
	else
	{
		m_rendererTransitionModel = RendererTransitionModel();
	}
	m_transitionRevealPosted.store(false, std::memory_order_release);
	if (!ShowRendererTransitionBlack("renderer-start"))
	{
		DEBUGLOG(
			"Renderer start cancelled: generation=%u "
			"failure=transition-black-unavailable",
			rendererGeneration);
		return;
	}
	// The fullscreen host itself displays its waiting surface when transitions
	// run without the optional black popup. Track the reveal obligation by the
	// exact renderer generation and target instead of popup visibility.
	m_rendererFirstFrameRevealPendingGeneration = rendererGeneration;
	m_rendererFirstFrameRevealTargetHwnd = m_rendererTargetHwnd;
	m_startupPresentationRevealGate.Arm(rendererGeneration);
	m_startupPresentationRevealReason = StartupPresentation::RevealReason::AlreadyReleased;

	// Get user-selectable options
	i = m_rendererDirectShowStartStopTimeMethodCombo.GetCurSel();
	assert(i >= 0);
	DirectShowStartStopTimeMethod directShowStartStopTimeMethod =
		(DirectShowStartStopTimeMethod)m_rendererDirectShowStartStopTimeMethodCombo.GetItemData(i);

	i = m_rendererVideoConversionCombo.GetCurSel();
	assert(i >= 0);
	VideoConversionOverride videoConversionOverride =
		(VideoConversionOverride)m_rendererVideoConversionCombo.GetItemData(i);

	i = m_rendererNominalRangeCombo.GetCurSel();
	assert(i >= 0);
	DXVA_NominalRange forceNominalRange =
		(DXVA_NominalRange)m_rendererNominalRangeCombo.GetItemData(i);

	i = m_rendererTransferFunctionCombo.GetCurSel();
	assert(i >= 0);
	DXVA_VideoTransferFunction forceVideoTransferFunction =
		(DXVA_VideoTransferFunction)m_rendererTransferFunctionCombo.GetItemData(i);

	i = m_rendererTransferMatrixCombo.GetCurSel();
	assert(i >= 0);
	DXVA_VideoTransferMatrix forceVideoTransferMatrix =
		(DXVA_VideoTransferMatrix)m_rendererTransferMatrixCombo.GetItemData(i);

	i = m_rendererPrimariesCombo.GetCurSel();
	assert(i >= 0);
	DXVA_VideoPrimaries forceVideoPrimaries =
		(DXVA_VideoPrimaries)m_rendererPrimariesCombo.GetItemData(i);

    DebugLog::Log("DISPLAY_STATE transition renderer=%ls generation=%u directshow_overrides nominal_range=%u transfer=%u matrix=%u primaries=%u; video_conversion=%u",
        m_activeRendererName.GetString(), rendererGeneration, forceNominalRange, forceVideoTransferFunction,
        forceVideoTransferMatrix, forceVideoPrimaries, videoConversionOverride);
    WindowsDisplayDiagnostics::Log(m_rendererTargetHwnd, "host-before-create", m_activeRendererName.GetString(), this);

	// Capture card always provides the clock
	ITimingClock* timingClock = m_captureDevice->GetTimingClock();
	if (!timingClock)
		FatalError(TEXT("Failed to get timing clock from capture card"));

	m_windowedVideoWindow.SetWindowTextW(TEXT("Starting..."));
	m_rendererState = RendererState::RENDERSTATE_STARTING;
	m_osdAcceptedInputColor.Reset();
	// Internal renderers are deliberately listed beside registered renderers,
	// but do not construct or register a DirectShow graph.
#if defined(_WIN64)
	if (selectedRenderer->backend == RendererBackend::LIBPLACEBO)
	{
		m_rendererConstructionActive = true;
		try
		{
			const auto profileSnapshot = m_profileRuntime.GetSnapshot();
			size_t alphaQueueCapacity = GetRendererVideoFrameQueueSizeMax();
			if (profileSnapshot && !profileSnapshot->queue.profile.empty())
			{
				alphaQueueCapacity = std::max<size_t>(1,
					profileSnapshot->queue.hasQueueSize ?
					profileSnapshot->queue.queueSize :
					m_profileBaseQueueCapacity);
			}
			const auto alphaDesired = PublishRendererQueueLaunchDesired(
				RendererQueueLaunchBackend::Alpha, alphaQueueCapacity,
				profileSnapshot ? profileSnapshot->generation : 0,
				"alpha-renderer-start");
			const auto alphaStart =
				m_queueLaunchContractModel.StartConstruction(
					rendererGeneration,
					RendererQueueLaunchBackend::Alpha);
			if (!alphaStart.accepted)
				throw std::runtime_error(
					"Alpha queue lifecycle construction was not accepted");
			m_videoRenderer = std::make_shared<LibplaceboPluginVideoRenderer>(
				*this,
				rendererGeneration,
				m_rendererTargetHwnd,
				timingClock,
				GetRendererVideoFrameUseQueue(),
				alphaQueueCapacity,
				videoConversionOverride,
				m_sceneAwareTimingCorrection);
			BindRendererResetSink();

			ApplyUnifiedProfileSnapshot(profileSnapshot, false);

			if (m_captureDeviceVideoState)
				PushRendererVideoState();

			m_videoRenderer->Build();
			m_videoRenderer->SetQueueFramePolicy(
				videoProcessorApp.GetQueueStartupPrerollFrames(),
				videoProcessorApp.GetQueueSteadyReserveFrames(),
				videoProcessorApp.HasQueueSteadyReserveFrames());
			m_videoRenderer->SetActivePictureLookaheadFrames(
				videoProcessorApp.GetActivePictureLookaheadFrames());
			ApplyRequestedShaderSelection();
			m_rendererTransitionWindow.KeepOnTop();
			// Match the DirectShow startup contract. Alpha owns its detector and
			// cadence policy inside the optional renderer, so the configured mode
			// must be forwarded before the first queued frame is accepted.
			m_videoRenderer->SetSceneAwareTimingCorrection(
				m_sceneAwareTimingCorrection);

            if (m_refreshHandoff)
            {
                auto& previous = static_cast<LibplaceboPluginVideoRenderer&>(*m_refreshHandoff);
                auto& next = static_cast<LibplaceboPluginVideoRenderer&>(*m_videoRenderer);
                if (!previous.TransferRefreshTo(next))
                    throw std::runtime_error("VP display handoff could not be accepted");
                m_refreshHandoff.reset();
            }
			// Prime visibility before opening capture admission. A renderer-only
			// restart must not undo a user's deliberate off-screen drag.
			m_previewRestorePending = firstRendererConstruction || m_alphaHostTransitionPending;
			UpdateEmbeddedPreview();
			m_videoRenderer->Start();
			m_freshRendererProfileConstruction = profileSnapshot &&
				!profileSnapshot->queue.profile.empty();
			m_freshRendererProfileRendererGeneration = rendererGeneration;
			m_freshRendererProfileSnapshotGeneration = profileSnapshot ?
				profileSnapshot->generation : 0;
			m_freshRendererProfileName = profileSnapshot ?
				profileSnapshot->queue.profile : std::string();
			m_rendererConstructionActive = false;
			if (m_wantToRestartRenderer)
				PostMessage(WM_MESSAGE_RENDERER_INTENT_READY, 0, 0);
			m_rendererStateText.SetWindowText(
				TEXT("Started VP Renderer, waiting for image..."));
		}
		catch (const std::exception& e)
		{
			m_rendererConstructionActive = false;
			DebugLog::Log("libplacebo renderer startup failed: %s", e.what());
			DestroyVideoRenderer();
			if (!m_rendererRetirementPending)
			{
				m_rendererTransitionWindow.Hide();
				m_windowedVideoWindow.ShowLogo(true);
			}
			m_rendererState = RendererState::RENDERSTATE_FAILED;
			m_rendererStateText.SetWindowText(TEXT("Failed"));

			wchar_t* ew = ToString(e.what());
			m_windowedVideoWindow.SetWindowText(ew);
			delete[] ew;

			m_rendererFullscreenCheck.SetCheck(FALSE);
			UpdateState();
			m_rendererRestartButton.EnableWindow(true);
		}

		DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::RenderStart(): End internal renderer")));
		return;
	}
#endif

	GUID* rendererClSID = &selectedRenderer->guid;
	const auto profileSnapshot = m_profileRuntime.GetSnapshot();
	size_t directShowQueueCapacity = std::max<size_t>(
		1, m_directShowQueueCapacity);
	if (profileSnapshot && !profileSnapshot->queue.profile.empty())
	{
		directShowQueueCapacity = std::max<size_t>(1,
			profileSnapshot->queue.hasQueueSize ?
			profileSnapshot->queue.queueSize : m_profileBaseQueueCapacity);
	}
	DebugLog::Log(
		"DirectShow queue launch selection: renderer=%S generation=%u "
		"profile=%s profile_generation=%llu capacity=%zu source=%s",
		static_cast<LPCTSTR>(m_activeRendererName), rendererGeneration,
		profileSnapshot && !profileSnapshot->queue.profile.empty() ?
			profileSnapshot->queue.profile.c_str() : "(none)",
		static_cast<unsigned long long>(
			profileSnapshot ? profileSnapshot->generation : 0),
		directShowQueueCapacity,
		profileSnapshot && !profileSnapshot->queue.profile.empty() ?
			"resolved-profile-before-construction" : "directshow-base");
	const RendererQueueLaunchDesired queueLaunchDesired =
		PublishRendererQueueLaunchDesired(
			RendererQueueLaunchBackend::DirectShow, directShowQueueCapacity,
			profileSnapshot ? profileSnapshot->generation : 0,
			"renderer-start");

	//
	// Construct renderer
	//

	try
	{
		m_rendererConstructionActive = true;
		const auto queueLaunchStart =
			m_queueLaunchContractModel.StartConstruction(
				rendererGeneration,
				RendererQueueLaunchBackend::DirectShow,
				m_queueLaunchContractManualRetryPending ?
					RendererQueueLaunchStartReason::ManualRetry :
					RendererQueueLaunchStartReason::Normal);
		if (!queueLaunchStart.accepted)
			throw std::runtime_error(
				"DirectShow queue lifecycle construction was not accepted");
		m_queueLaunchContractManualRetryPending = false;
		if (IsEqualCLSID(*rendererClSID, CLSID_MPCVR))
			m_videoRenderer = std::make_shared<DirectShowMPCVideoRenderer>(
				*this, rendererGeneration, m_rendererTargetHwnd, GetSafeHwnd(),
				WM_MESSAGE_DIRECTSHOW_NOTIFICATION,
				WM_MESSAGE_DIRECTSHOW_OWNER_COMPLETION, timingClock,
				directShowStartStopTimeMethod,
				GetRendererVideoFrameUseQueue(),
				directShowQueueCapacity,
				queueLaunchDesired.effectiveRevision,
				queueLaunchDesired.profileGeneration,
				videoConversionOverride, forceNominalRange,
				forceVideoTransferFunction, forceVideoTransferMatrix,
				forceVideoPrimaries);
		else if (IsEqualCLSID(
			*rendererClSID, CLSID_EnhancedVideoRenderer))
			m_videoRenderer =
				std::make_shared<DirectShowEnhancedVideoRenderer>(
					*this, rendererGeneration, m_rendererTargetHwnd, GetSafeHwnd(),
					WM_MESSAGE_DIRECTSHOW_NOTIFICATION,
					WM_MESSAGE_DIRECTSHOW_OWNER_COMPLETION, timingClock,
					directShowStartStopTimeMethod,
					GetRendererVideoFrameUseQueue(),
					directShowQueueCapacity,
					queueLaunchDesired.effectiveRevision,
					queueLaunchDesired.profileGeneration,
					videoConversionOverride);
		else if (m_activeRendererName.Find(TEXT("madVR")) >= 0)
			m_videoRenderer =
				std::make_shared<DirectShowGenericHDRVideoRenderer>(
					*rendererClSID, *this, rendererGeneration, m_rendererTargetHwnd,
					GetSafeHwnd(), WM_MESSAGE_DIRECTSHOW_NOTIFICATION,
					WM_MESSAGE_DIRECTSHOW_OWNER_COMPLETION, timingClock,
					directShowStartStopTimeMethod,
					GetRendererVideoFrameUseQueue(),
					directShowQueueCapacity,
					queueLaunchDesired.effectiveRevision,
					queueLaunchDesired.profileGeneration,
					videoConversionOverride, forceNominalRange,
					forceVideoTransferFunction, forceVideoTransferMatrix,
					forceVideoPrimaries);
		else
			m_videoRenderer =
				std::make_shared<DirectShowGenericVideoRenderer>(
					*rendererClSID, *this, rendererGeneration, m_rendererTargetHwnd,
					GetSafeHwnd(), WM_MESSAGE_DIRECTSHOW_NOTIFICATION,
					WM_MESSAGE_DIRECTSHOW_OWNER_COMPLETION, timingClock,
					directShowStartStopTimeMethod,
					GetRendererVideoFrameUseQueue(),
					directShowQueueCapacity,
					queueLaunchDesired.effectiveRevision,
					queueLaunchDesired.profileGeneration,
					videoConversionOverride);
		BindRendererResetSink();
		if (const auto directShowRenderer =
			std::dynamic_pointer_cast<DirectShowVideoRenderer>(m_videoRenderer))
		{
			directShowRenderer->SetFrameQueueConstructionContract(
				queueLaunchDesired.key.capacity,
				queueLaunchDesired.effectiveRevision,
				queueLaunchDesired.profileGeneration);
		}

		ApplyUnifiedProfileSnapshot(profileSnapshot, false);

		if (m_captureDeviceVideoState)
			PushRendererVideoState();

		m_videoRenderer->Build();
		m_videoRenderer->SetQueueFramePolicy(
			videoProcessorApp.GetQueueStartupPrerollFrames(),
			videoProcessorApp.GetQueueSteadyReserveFrames(),
			videoProcessorApp.HasQueueSteadyReserveFrames());
		m_videoRenderer->SetPresentationLeadFrames(
			videoProcessorApp.GetPresentationLeadFrames(),
			videoProcessorApp.HasPresentationLeadFrames());
		m_videoRenderer->SetActivePictureLookaheadFrames(
			videoProcessorApp.GetActivePictureLookaheadFrames());
		ApplyRequestedShaderSelection();
		m_rendererTransitionWindow.KeepOnTop();
		m_videoRenderer->SetSceneAwareTimingCorrection(m_sceneAwareTimingCorrection);
		m_videoRenderer->SetSceneCorrectionUpstreamSample(
			m_sceneCorrectionUpstreamSample);
		m_videoRenderer->SetSubtitleRepositioningMode(
			m_subtitleRepositionMode);
		m_videoRenderer->Start();
		m_freshRendererProfileConstruction = profileSnapshot &&
			!profileSnapshot->queue.profile.empty();
		m_freshRendererProfileRendererGeneration = rendererGeneration;
		m_freshRendererProfileSnapshotGeneration = profileSnapshot ?
			profileSnapshot->generation : 0;
		m_freshRendererProfileName = profileSnapshot ?
			profileSnapshot->queue.profile : std::string();
		m_rendererConstructionActive = false;
		if (m_wantToRestartRenderer)
			PostMessage(WM_MESSAGE_RENDERER_INTENT_READY, 0, 0);

		m_rendererStateText.SetWindowText(TEXT("Started HDR renderer, waiting for image..."));

	}
	catch (std::runtime_error e)
	{
		m_rendererConstructionActive = false;
		DestroyVideoRenderer();
		if (m_rendererRetirementPending)
		{
			DebugLog::Log(
				"DirectShow startup fallback deferred until failed renderer retirement completes: %s",
				e.what());
			m_rendererState = RendererState::RENDERSTATE_FAILED;
			m_rendererStateText.SetWindowText(TEXT("Failed"));
			return;
		}

		try
		{
			m_rendererConstructionActive = true;
			if (IsEqualCLSID(*rendererClSID, CLSID_MPCVR))
			{
				m_videoRenderer = std::make_shared<DirectShowMPCVideoRenderer>(
					*this,
					rendererGeneration,
					m_rendererTargetHwnd,
					this->GetSafeHwnd(),
					WM_MESSAGE_DIRECTSHOW_NOTIFICATION,
					WM_MESSAGE_DIRECTSHOW_OWNER_COMPLETION,
					timingClock,
					directShowStartStopTimeMethod,
					GetRendererVideoFrameUseQueue(),
					directShowQueueCapacity,
					queueLaunchDesired.effectiveRevision,
					queueLaunchDesired.profileGeneration,
					videoConversionOverride,
					forceNominalRange,
					forceVideoTransferFunction,
					forceVideoTransferMatrix,
					forceVideoPrimaries);
			}
			else if (IsEqualCLSID(*rendererClSID, CLSID_EnhancedVideoRenderer))
			{
				m_videoRenderer = std::make_shared<DirectShowEnhancedVideoRenderer>(
					*this,
					rendererGeneration,
					m_rendererTargetHwnd,
					this->GetSafeHwnd(),
					WM_MESSAGE_DIRECTSHOW_NOTIFICATION,
					WM_MESSAGE_DIRECTSHOW_OWNER_COMPLETION,
					timingClock,
					directShowStartStopTimeMethod,
					GetRendererVideoFrameUseQueue(),
					directShowQueueCapacity,
					queueLaunchDesired.effectiveRevision,
					queueLaunchDesired.profileGeneration,
					videoConversionOverride);
			}
			else
				m_videoRenderer = std::make_shared<DirectShowGenericVideoRenderer>(
					*rendererClSID,
					*this,
					rendererGeneration,
					m_rendererTargetHwnd,
					this->GetSafeHwnd(),
					WM_MESSAGE_DIRECTSHOW_NOTIFICATION,
					WM_MESSAGE_DIRECTSHOW_OWNER_COMPLETION,
					timingClock,
					directShowStartStopTimeMethod,
					GetRendererVideoFrameUseQueue(),
					directShowQueueCapacity,
					queueLaunchDesired.effectiveRevision,
					queueLaunchDesired.profileGeneration,
					videoConversionOverride);

			if (!m_videoRenderer)
				FatalError(TEXT("Failed to build DirectShow Video Renderer"));
			BindRendererResetSink();
			if (const auto directShowRenderer =
				std::dynamic_pointer_cast<DirectShowVideoRenderer>(m_videoRenderer))
			{
				directShowRenderer->SetFrameQueueConstructionContract(
					queueLaunchDesired.key.capacity,
					queueLaunchDesired.effectiveRevision,
					queueLaunchDesired.profileGeneration);
			}

			if (m_captureDeviceVideoState)
				PushRendererVideoState();

			m_videoRenderer->Build();
			m_videoRenderer->SetQueueFramePolicy(
				videoProcessorApp.GetQueueStartupPrerollFrames(),
				videoProcessorApp.GetQueueSteadyReserveFrames(),
				videoProcessorApp.HasQueueSteadyReserveFrames());
			m_videoRenderer->SetPresentationLeadFrames(
				videoProcessorApp.GetPresentationLeadFrames(),
				videoProcessorApp.HasPresentationLeadFrames());
			m_videoRenderer->SetActivePictureLookaheadFrames(
				videoProcessorApp.GetActivePictureLookaheadFrames());
			m_rendererTransitionWindow.KeepOnTop();
			m_videoRenderer->SetSceneAwareTimingCorrection(m_sceneAwareTimingCorrection);
			m_videoRenderer->SetSceneCorrectionUpstreamSample(
				m_sceneCorrectionUpstreamSample);
			m_videoRenderer->SetSubtitleRepositioningMode(
				m_subtitleRepositionMode);
			m_videoRenderer->Start();
			m_freshRendererProfileConstruction = profileSnapshot &&
				!profileSnapshot->queue.profile.empty();
			m_freshRendererProfileRendererGeneration = rendererGeneration;
			m_freshRendererProfileSnapshotGeneration = profileSnapshot ?
				profileSnapshot->generation : 0;
			m_freshRendererProfileName = profileSnapshot ?
				profileSnapshot->queue.profile : std::string();
			m_rendererConstructionActive = false;
			if (m_wantToRestartRenderer)
				PostMessage(WM_MESSAGE_RENDERER_INTENT_READY, 0, 0);

			m_rendererStateText.SetWindowText(TEXT("Started, waiting for image..."));
		}
		catch (std::runtime_error e)
		{
			m_rendererConstructionActive = false;
			DestroyVideoRenderer();
			if (!m_rendererRetirementPending)
			{
				m_rendererTransitionWindow.Hide();
				m_windowedVideoWindow.ShowLogo(true);
			}

			m_rendererState = RendererState::RENDERSTATE_FAILED;
			m_rendererStateText.SetWindowText(TEXT("Failed"));

			// Show error in renderer box
			wchar_t* ew = ToString(e.what());
			m_windowedVideoWindow.SetWindowText(ew);
			delete[] ew;

			// Ensure we're not full screen anymore and update state
			m_rendererFullscreenCheck.SetCheck(FALSE);
			UpdateState();

			// Give the user a chance to try again
			m_rendererRestartButton.EnableWindow(true);
		}
	}

	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::RenderStart(): End")));
}


void CVideoProcessorDlg::RenderStop()
{
	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::RenderStop(): Begin")));

	if (RendererResetOperationInProgress())
	{
		const RendererResetCoordinator::Diagnostics diagnostics =
			m_rendererResetCoordinator->GetDiagnostics();
		const ULONGLONG now = GetTickCount64();
		if (m_lastResetDeferralLogTick == 0 ||
			now - m_lastResetDeferralLogTick >= 5000)
		{
			m_lastResetDeferralLogTick = now;
			DebugLog::Log(
				"Renderer stop deferred: graph-control request=%llu generation=%u "
				"is still active; UI remains available",
				static_cast<unsigned long long>(
					diagnostics.activeOperationId),
				diagnostics.rendererGeneration);
		}
		return;
	}

    WindowsDisplayDiagnostics::Log(m_rendererTargetHwnd, "host-before-stop", m_activeRendererName.GetString(), this);
	// Cancel any pending EOTF change restart timer - a restart is already happening
	KillTimer(EOTF_CHANGE_RESTART_TIMER_ID);
	KillTimer(LLDV_CHANGE_RESTART_TIMER_ID);
	KillTimer(LLDV_PROFILE_APPLY_TIMER_ID);
	m_eotfTransition.Reset(EOTF::UNKNOWN);
	m_lldvChangeRestartDelaySeconds = -1;
	m_lldvProfileApplyPending = false;
	m_lldvRestartPending = false;
	// A renderer-only restart must preserve a confirmed LLDV candidate. The
	// capture-state path clears it when the input genuinely returns to SDR.

	assert(m_captureDevice);
	assert(m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING);

	assert(m_videoRenderer);
	assert(m_rendererState == RendererState::RENDERSTATE_RENDERING);

	assert(m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING);

	assert(m_videoRenderer);
	assert(m_rendererState == RendererState::RENDERSTATE_RENDERING);

	if (!ShowRendererTransitionBlack("renderer-stop"))
	{
		DEBUGLOG(
			"Renderer stop cancelled: generation=%u "
			"failure=transition-black-unavailable",
			m_rendererGeneration.load(std::memory_order_acquire));
		return;
	}
	m_transitionRevealPosted.store(true, std::memory_order_release);
	// Gate new callbacks first. DirectShow Stop/BeginFlush must run before the
	// drain wait because an unbuffered callback can be blocked in Receive until
	// downstream graph control releases it.
	PauseRendererIngress();

	// Update internal state before call to StartCapture as that might be synchronous
	m_rendererState = RendererState::RENDERSTATE_STOPPING;
	m_profileRuntime.ResetSourceAspect();
	m_osdAcceptedInputColor.Reset();

	const std::shared_ptr<RendererIngressState> ingress =
		m_rendererIngressState;
	const ULONGLONG stopQueuedTick = GetTickCount64();
	DebugLog::Log(
		"Renderer stop dispatch: phase=before-stop generation=%u "
		"renderer=%S renderer_state=%d target=%p fullscreen_host=%p "
		"fullscreen_intent=%d foreground=%p focus=%p",
		m_rendererGeneration.load(std::memory_order_acquire),
		static_cast<LPCTSTR>(m_activeRendererName),
		static_cast<int>(m_rendererState),
		m_rendererTargetHwnd,
		m_fullScreenVideoWindow ? m_fullScreenVideoWindow->GetHWND() : nullptr,
		m_rendererFullscreenCheck.GetCheck() ? 1 : 0,
		reinterpret_cast<void*>(::GetForegroundWindow()),
		reinterpret_cast<void*>(::GetFocus()));
	m_videoRenderer->StopWithIngressDrain([ingress]()
		{
			ingress->WaitForDrain();
		});
	DebugLog::Log(
		"Renderer stop dispatch: phase=after-stop-call return_ms=%llu "
		"generation=%u renderer_state=%d target=%p fullscreen_host=%p "
		"fullscreen_intent=%d foreground=%p focus=%p",
		static_cast<unsigned long long>(GetTickCount64() - stopQueuedTick),
		m_rendererGeneration.load(std::memory_order_acquire),
		static_cast<int>(m_rendererState),
		m_rendererTargetHwnd,
		m_fullScreenVideoWindow ? m_fullScreenVideoWindow->GetHWND() : nullptr,
		m_rendererFullscreenCheck.GetCheck() ? 1 : 0,
		reinterpret_cast<void*>(::GetForegroundWindow()),
		reinterpret_cast<void*>(::GetFocus()));

	m_rendererStateText.SetWindowText(TEXT("Stopping"));

	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::RenderStop(): End")));
}


void CVideoProcessorDlg::RenderRemove()
{
	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::RenderRemove(): Begin")));

	assert(m_videoRenderer);
	assert(m_rendererState == RendererState::RENDERSTATE_STOPPED);
	assert(!m_rendererIngressState->IsAdmitting());

	DestroyVideoRenderer();

	if (!m_rendererRetirementPending && !m_failedRendererRetirement)
		m_rendererState = RendererState::RENDERSTATE_UNKNOWN;

	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::RenderRemove(): End")));
}


void CVideoProcessorDlg::DestroyVideoRenderer()
{
	m_shaderLoadingWindow.Hide();
	m_shaderLoadingPendingTick = 0;
	m_shaderLoadingPopupShownTick = 0;
	m_freshRendererProfileConstruction = false;
	m_freshRendererProfileRendererGeneration = 0;
	m_freshRendererProfileSnapshotGeneration = 0;
	m_freshRendererProfileName.clear();
	if (!m_videoRenderer)
		return;
	if (m_fullscreenRetargetPending)
		ClearFullscreenRetarget(true);
#if defined(_WIN64)
    // Only a rejected capture change or an expired signal-loss grace enters
    // the fixed-rate path. Ordinary profile restarts restore the desktop.
    const bool resync = !m_alphaHostTransitionPending && m_rendererCaptureVideoStateNotificationSequence &&
        m_captureDeviceVideoState && (!m_captureDeviceVideoState->valid ||
        m_rendererCaptureVideoStateNotificationSequence != m_appliedCaptureVideoStateNotificationSequence);
    if ((m_alphaHostTransitionPending || resync) && !m_refreshHandoff &&
        m_rendererState == RendererState::RENDERSTATE_STOPPED)
    {
        m_refreshCaptureSequence = m_rendererCaptureVideoStateNotificationSequence;
        m_refreshHandoffReason = resync ? RefreshHandoffReason::FixedResync : RefreshHandoffReason::HostChange;
        if (resync)
        {
            m_refreshOutputName = m_fullscreenMonitorName;
            m_refreshOutputMonitor = MonitorFromWindow(m_rendererTargetHwnd, MONITOR_DEFAULTTONULL);
            std::lock_guard<std::mutex> sourceLock(m_captureVideoStateNotificationMutex);
            m_refreshCaptureEpoch = m_captureVideoStateSourceEpoch;
        }
        auto* vp = dynamic_cast<LibplaceboPluginVideoRenderer*>(m_videoRenderer.get());
        if (vp && CanContinueRefreshHandoff() && (resync ?
            vp->PrepareFixedRefreshHandoff(m_sceneAwareTimingCorrection) :
            vp->PrepareRefreshHandoff(m_sceneAwareTimingCorrection)))
            m_refreshHandoff = m_videoRenderer;
    }
#endif
	m_rendererCaptureVideoStateNotificationSequence = 0;
	m_rendererIngressState->AcknowledgeCaptureSequence(0);

	// Releasing a windowed renderer can synchronously pump WM_PAINT and other
	// window messages.  Detach the shared pointer before invoking the destructor
	// so a reentrant handler cannot call a virtual method on an object whose
	// derived destructor has already completed.
	std::shared_ptr<IVideoRenderer> rendererToDestroy =
		std::atomic_exchange_explicit(
			&m_videoRenderer,
			std::shared_ptr<IVideoRenderer>(),
			std::memory_order_acq_rel);
	PublishActiveProfileStatus();
	m_dropDiagnosticRenderer = nullptr;
	m_dropDiagnosticInitialized = false;
	rendererToDestroy->SetResetRequestSink({});
	RevokeRendererResetSink();

	DbgLog((LOG_TRACE, 1,
		TEXT("CVideoProcessorDlg::DestroyVideoRenderer(): Renderer detached before destruction")));
	DebugLog::Log(
		"Renderer teardown: detached renderer before destruction to block reentrant callbacks");

	// Final swapchain/device release can enter the driver. Both DirectShow and
	// VP Renderer retirement therefore use the lifecycle worker; replacement
	// construction waits for durable restoration before a successor is built.
	m_rendererRetirementPending = true;
	m_rendererRetirementToken++;
	m_retiringRendererName = m_activeRendererName;
	m_retiringRendererGeneration =
		m_rendererGeneration.load(std::memory_order_acquire);
	m_retiringRendererActionGeneration = m_retiringRendererGeneration;
	m_retiringRendererActionSnapshot = m_profileRuntime.GetSnapshot();
	m_retiringRendererActionSelectorIndex = m_activeRendererSelectorIndex;
	m_retiringRendererActionIsAlpha = !m_activeRendererIsDirectShow;
	DebugLog::Log(
		"Renderer retirement queued: process=%lu generation=%u renderer=%S "
		"token=%llu target=%p fullscreen_host=%p fullscreen_intent=%d "
		"ui_thread=%lu purpose=%s",
		GetCurrentProcessId(), m_retiringRendererGeneration,
		static_cast<LPCTSTR>(m_retiringRendererName),
		static_cast<unsigned long long>(m_rendererRetirementToken),
		m_rendererTargetHwnd,
		m_fullScreenVideoWindow ? m_fullScreenVideoWindow->GetHWND() : nullptr,
		m_rendererFullscreenCheck.GetCheck() ? 1 : 0,
		GetCurrentThreadId(),
		m_wantToTerminate ? "application-shutdown" : "replacement-handoff");
	const bool queued = m_rendererRetirementService.Retire(
		std::move(rendererToDestroy), m_rendererRetirementToken,
		GetSafeHwnd(), WM_MESSAGE_RENDERER_RETIRED,
		m_wantToTerminate
			? RendererRetirementService::Purpose::ApplicationShutdown
			: RendererRetirementService::Purpose::ReplacementHandoff);
	if (!queued)
		throw std::runtime_error("Renderer retirement service is closed");
}


void CVideoProcessorDlg::RenderGUIClear()
{
	// Renderer group
	m_rendererDetailStringStatic.SetWindowText(TEXT("")) ;

	// Renderer Queue group
	m_rendererVideoFrameQueueSizeText.SetWindowText(TEXT("")) ;
	m_rendererDroppedFrameCountText.SetWindowText(TEXT("")) ;

	// Renderer latency (ms) group
	m_rendererLatencyToVPText.SetWindowText(TEXT("")) ;
	m_rendererLatencyDsLeadText.SetWindowText(TEXT("")) ;
	m_rendererLatencyToDSText.SetWindowText(TEXT("")) ;

	m_windowedVideoWindow.ShowLogo(true);
}


bool CVideoProcessorDlg::ShowRendererTransitionBlack(const char* reason)
{
	// The transition popup can retain input focus/z-order during windowed and
	// fullscreen target changes. Keep the lifecycle state machine intact, but
	// deliberately run transitions without creating an opaque cover window.
	m_rendererTransitionWindow.Hide();
	m_transitionBlackStartTick = GetTickCount64();
	DebugLog::Log(
		"Renderer transition: process=%lu generation=%u event=black-suppressed "
		"reason=%s renderer=%S target=%p",
		GetCurrentProcessId(),
		m_rendererGeneration.load(std::memory_order_acquire),
		reason ? reason : "unknown",
		static_cast<LPCTSTR>(m_activeRendererName),
		m_rendererTargetHwnd);
	return true;
}


void CVideoProcessorDlg::OnRendererRestartRequired(uint32_t rendererGeneration)
{
	PostMessage(
		WM_MESSAGE_RENDERER_RESTART_REQUIRED,
		0,
		static_cast<LPARAM>(rendererGeneration));
}


void CVideoProcessorDlg::PauseRendererIngress()
{
	m_rendererIngressState->CloseAdmission();
}


void CVideoProcessorDlg::WaitForRendererIngressDrain()
{
	m_rendererIngressState->WaitForDrain();
}


void CVideoProcessorDlg::ResumeRendererIngress()
{
	assert(m_rendererIngressState->ActiveLeases() == 0);
	const RendererIngressState::CaptureSequenceSnapshot ingress =
		m_rendererIngressState->CaptureSequences();
	// A retained-invalid publication already acknowledges that the existing
	// renderer state remains authoritative. Do not replace that admission
	// acknowledgement with the older renderer-state sequence during a graph
	// reset; doing so would strand ingress until another state notification.
	if (ingress.required != ingress.acknowledged)
	{
		m_rendererIngressState->AcknowledgeCaptureSequence(
			m_rendererCaptureVideoStateNotificationSequence);
	}
	m_rendererIngressState->OpenAdmission();
}


void CVideoProcessorDlg::BindRendererResetSink()
{
	if (!m_videoRenderer || !m_rendererResetCoordinator)
		return;

	RevokeRendererResetSink();
	const RendererResetCoordinator::Binding binding =
		m_rendererResetCoordinator->Bind(
			m_rendererGeneration.load(std::memory_order_acquire));
	m_rendererResetBindingToken = binding.token;
	m_videoRenderer->SetResetRequestSink(binding.sink);
}


void CVideoProcessorDlg::RevokeRendererResetSink()
{
	if (m_outputReadinessGraphReprimeActive)
	{
		DebugLog::Log(
			"Output readiness graph re-prime operation cancelled: "
			"reason=renderer-reset-binding-revoked "
			"action=clear-active-operation-provenance");
		m_outputReadinessGraphReprimeActive = false;
	}
	m_outputReadinessResetCompletion.Reset();
	m_outputReadinessExistingGraphResetCompletion.Reset();
	m_outputReadinessRetargetSettleLineageGeneration = 0;
	if (m_rendererResetCoordinator && m_rendererResetBindingToken != 0)
	{
		m_rendererResetCoordinator->Revoke(m_rendererResetBindingToken);
		m_rendererResetBindingToken = 0;
	}
}


void CVideoProcessorDlg::PumpRendererResetMailbox()
{
	if (!m_rendererResetCoordinator)
		return;

	const ULONGLONG now = GetTickCount64();
	const uint32_t currentGeneration =
		m_rendererGeneration.load(std::memory_order_acquire);
	const RendererTransitionKey expectedTransitionKey =
		m_rendererTransitionModel.Key();
	RendererResetCoordinator::OperationResult completion;
	if (m_rendererResetCoordinator->ConsumeCompletion(
			currentGeneration,
			m_videoRenderer &&
				m_rendererState == RendererState::RENDERSTATE_RENDERING,
			completion,
			expectedTransitionKey.transitionToken,
			expectedTransitionKey.targetRevision,
			m_rendererResetTransitionActive &&
				m_rendererTransitionModel.State() ==
					RendererTransitionState::Resetting))
	{
		RendererTransitionKey transitionKey;
		transitionKey.rendererGeneration =
			completion.rendererGeneration;
		transitionKey.transitionToken =
			completion.transitionToken;
		transitionKey.targetRevision =
			completion.targetRevision;
		const bool currentSuccess =
			completion.succeeded &&
			!completion.staleGeneration &&
			!completion.restartRequired;
		const RendererTransitionModel::Actions actions =
			m_rendererTransitionModel.OnResetCompleted(
				transitionKey, currentSuccess);
		const bool modelAccepted =
			m_rendererTransitionModel.Key() == transitionKey &&
			(currentSuccess ?
				m_rendererTransitionModel.State() ==
					RendererTransitionState::AwaitingFrame :
				m_rendererTransitionModel.State() ==
					RendererTransitionState::FailedCovered);
        if (currentSuccess && modelAccepted && !m_activeRendererIsDirectShow &&
            RestartsPlaybackStatistics(completion.request.reason))
            m_osdPlaybackSession.Restart();
		const bool expectedLifecycleCancellation = !currentSuccess &&
			completion.failure == "renderer selection is no longer usable" &&
			(completion.staleGeneration || !m_videoRenderer ||
				m_rendererState != RendererState::RENDERSTATE_RENDERING);
		DEBUGLOG(
			"Reset %s: operation=%llu request=%llu generation=%u "
			"current_generation=%u reason=%s origin=%s "
			"origin_generation=%llu contributors=0x%x scope=%s%s%s",
			currentSuccess ? "completed" :
				expectedLifecycleCancellation ? "cancelled" : "failed",
			static_cast<unsigned long long>(completion.operationId),
			static_cast<unsigned long long>(completion.request.sequence),
			completion.rendererGeneration,
			currentGeneration,
			CStringA(ToString(completion.request.reason)).GetString(),
			ResetOriginName(completion.request.origin),
			static_cast<unsigned long long>(
				completion.request.originGeneration),
			static_cast<unsigned int>(
				completion.request.originContributors),
			ResetScopeName(completion.request.scope),
			completion.failure.empty() ? "" : " failure=",
			completion.failure.empty() ? "" : completion.failure.c_str());
		if (completion.request.reason == RendererResetReason::HostTransition ||
			completion.request.reason == RendererResetReason::RendererSwitch)
		{
			if (currentSuccess && m_videoRenderer)
			{
				// The request-time estimate covers the configured delay.  Extend it
				// from the actual completion too, so advisory telemetry cannot race
				// a late existing reset.
				m_videoRenderer->SetPostStallResetTelemetrySuppressedUntil(
					now + PostStallResetAdvisor::QUIET_WINDOW_MS);
			}
			DebugLog::Log(
				"Transition reset %s: trigger=%s generation=%u request=%llu "
				"scope=%s result=%s action=post-stall-telemetry-settling",
				currentSuccess ? "resolved" : "failed",
				completion.request.reason == RendererResetReason::HostTransition ?
					"fullscreen-entry" : "renderer-switch",
				completion.rendererGeneration,
				static_cast<unsigned long long>(completion.request.sequence),
				ResetScopeName(completion.request.scope),
				currentSuccess ? "existing-auto-reset-completed" :
					"existing-auto-reset-failed");
		}
		const bool outputReadinessGraphReprime =
			RendererResetPreservesReadinessDisplayMeasurement(
				completion.request.scope,
				completion.request.originContributors);
		if (currentSuccess && m_activeRendererIsDirectShow &&
			outputReadinessGraphReprime)
		{
			RendererLivenessSnapshot snapshot;
			const bool usableSnapshot = m_videoRenderer &&
				m_videoRenderer->GetLivenessSnapshot(snapshot) &&
				snapshot.supported && snapshot.queueEpoch != 0;
			const DisplayTimingSnapshot timing =
				g_displayRefreshRateSampler->GetTimingSnapshot();
			const uint64_t completionGeneration =
				(static_cast<uint64_t>(m_transitionGeneration) << 32) ^
				(timing.generation & 0xffffffffULL);
			if (m_outputReadinessResetCompletion.MarkCompleted(
				completionGeneration, usableSnapshot ? snapshot.queueEpoch : 0))
			{
				DebugLog::Log(
					"Output readiness reset completed: generation=%llu epoch=%llu "
					"converted=%zu/%zu reserve=%zu",
					static_cast<unsigned long long>(
						completionGeneration),
					static_cast<unsigned long long>(snapshot.queueEpoch),
					snapshot.convertedQueueDepth, snapshot.queueCapacity,
					snapshot.deliveryReserveFrames);
			}
			else
			{
				DebugLog::Log(
					"Output readiness reset completed without a usable VP queue "
					"snapshot: generation=%llu action=await-stable-snapshot",
					static_cast<unsigned long long>(completionGeneration));
			}
		}
		if (currentSuccess && m_activeRendererIsDirectShow &&
			completion.request.scope != RendererResetScope::LiveQueue &&
			!outputReadinessGraphReprime)
		{
			// A completed stop/run or retarget transaction may represent a real
			// HDMI re-sync even when the renderer object itself survived. A
			// LiveQueue reset only flushes VP source queues while madVR and the
			// graph keep running, so it intentionally preserves measurement history.
			g_displayRefreshRateSampler->ResetMeasurement();
			DebugLog::Log(
				"Display-rate measurement reset after successful DirectShow graph reset: "
				"operation=%llu reason=%s scope=%s",
				static_cast<unsigned long long>(completion.operationId),
				CStringA(ToString(completion.request.reason)).GetString(),
				ResetScopeName(completion.request.scope));

			RendererLivenessSnapshot snapshot;
			const bool usableSnapshot = m_videoRenderer &&
				m_videoRenderer->GetLivenessSnapshot(snapshot) &&
				snapshot.supported && snapshot.queueEpoch != 0;
			const DisplayTimingSnapshot timing =
				g_displayRefreshRateSampler->GetTimingSnapshot();
			const uint64_t completionGeneration =
				(static_cast<uint64_t>(m_transitionGeneration) << 32) ^
				(timing.generation & 0xffffffffULL);
			if (m_outputReadinessExistingGraphResetCompletion.MarkCompleted(
				completionGeneration, usableSnapshot ? snapshot.queueEpoch : 0))
			{
				m_outputReadinessExistingGraphReservePublishedEpoch = 0;
				DebugLog::Log(
					"Output readiness will adopt fresh DirectShow graph reset: "
					"generation=%llu epoch=%llu reason=%s",
					static_cast<unsigned long long>(
						completionGeneration),
					static_cast<unsigned long long>(snapshot.queueEpoch),
					CStringA(ToString(completion.request.reason)).GetString());
			}
			else
			{
				DebugLog::Log(
					"DirectShow graph reset completed without a usable VP queue "
					"snapshot: generation=%llu action=await-stable-snapshot",
					static_cast<unsigned long long>(completionGeneration));
			}
			if (completion.request.scope == RendererResetScope::GraphRetarget)
				m_outputReadinessRetargetSettleLineageGeneration =
					completionGeneration;
		}
		const bool retargetSettleContributor = RendererResetHasOrigin(
			completion.request.originContributors,
			RendererResetOrigin::AutomaticRetargetSettle);
		if (currentSuccess && m_activeRendererIsDirectShow &&
			retargetSettleContributor &&
			completion.request.scope == RendererResetScope::LiveQueue &&
			m_outputReadinessRetargetSettleLineageGeneration != 0)
		{
			RendererLivenessSnapshot snapshot;
			const bool usableSnapshot = m_videoRenderer &&
				m_videoRenderer->GetLivenessSnapshot(snapshot) &&
				snapshot.supported && snapshot.queueEpoch != 0;
			const uint64_t lineageGeneration =
				m_outputReadinessRetargetSettleLineageGeneration;
			const bool bound =
				m_outputReadinessExistingGraphResetCompletion.MarkCompleted(
					lineageGeneration,
					usableSnapshot ? snapshot.queueEpoch : 0);
			m_outputReadinessExistingGraphReservePublishedEpoch = 0;
			m_outputReadinessRetargetSettleLineageGeneration = 0;
			DebugLog::Log(
				"Post-retarget queue settle completed: generation=%llu "
				"origin=automatic-retarget-settle epoch=%llu snapshot=%s "
				"action=%s",
				static_cast<unsigned long long>(lineageGeneration),
				static_cast<unsigned long long>(
					usableSnapshot ? snapshot.queueEpoch : 0),
				usableSnapshot ? "coherent" : "awaiting-coherent",
				bound ? "advance-readiness-lineage" :
					"await-stable-snapshot");
		}
		else if (retargetSettleContributor &&
			!RendererResetKeepsFreshRetargetSettleLineage(
				completion.request.scope, currentSuccess) &&
			(completion.request.scope != RendererResetScope::LiveQueue ||
			 !currentSuccess))
		{
			// A covering graph operation already published its own fresh lineage;
			// a failed operation will remain covered by normal restart recovery.
			m_outputReadinessRetargetSettleLineageGeneration = 0;
		}
		if (RendererResetHasOrigin(
				completion.request.originContributors,
				RendererResetOrigin::AutomaticReadiness))
			m_outputReadinessGraphReprimeActive = false;
		if (currentSuccess && m_activeRendererIsDirectShow &&
			(completion.request.scope == RendererResetScope::Graph ||
			 completion.request.scope == RendererResetScope::GraphRetarget))
		{
			RendererLivenessSnapshot recoverySnapshot;
			if (m_videoRenderer &&
				m_videoRenderer->GetLivenessSnapshot(recoverySnapshot) &&
				recoverySnapshot.supported)
			{
				m_directShowGraphRecoveryAwaitingHealth = true;
				m_directShowGraphRecoveryWasRetarget =
					completion.request.scope == RendererResetScope::GraphRetarget;
				m_directShowRecoveryRebuildRequested = false;
				m_directShowGraphRecoveryGeneration = currentGeneration;
				m_directShowGraphRecoveryEpoch = recoverySnapshot.queueEpoch;
				m_directShowGraphRecoveryStartedTick = now;
				DebugLog::Log(
					"DirectShow graph recovery awaiting health: generation=%u "
					"epoch=%llu reason=%s",
					currentGeneration,
					static_cast<unsigned long long>(
						recoverySnapshot.queueEpoch),
					CStringA(ToString(completion.request.reason)).GetString());
			}
		}
		if (currentSuccess && m_activeRendererIsDirectShow &&
			completion.request.scope == RendererResetScope::GraphRetarget)
		{
			// RetargetWindowWithIngressDrain performs the HWND transaction and an
			// immediate graph re-prime, but madVR's new windowed/exclusive
			// presentation path can settle later.  Preserve the long-proven,
			// configurable delayed queue flush as a second, LiveQueue-only phase.
			// This is deliberately timing-method agnostic: Rational and Clock
			// modes exhibit the same downstream transition race.
			const UINT delayMs = static_cast<UINT>(
				m_queueResetDelaySeconds * 1000);
			const bool fullscreenEntry = !m_fullscreenRetargetExiting &&
				m_fullscreenEntryTransitionPending;
			m_fullscreenEntryTransitionPending = false;
			const RendererResetCoordinator::SubmissionReceipt receipt =
				RequestRendererReset(
					fullscreenEntry ? RendererResetReason::HostTransition :
						RendererResetReason::DisplayTransition,
					false, delayMs,
					RendererResetOrigin::AutomaticRetargetSettle,
					m_outputReadinessRetargetSettleLineageGeneration);
			const bool settleCovered = receipt.accepted &&
				RendererResetHasOrigin(receipt.selectedOriginContributors,
					RendererResetOrigin::AutomaticRetargetSettle);
			if (!settleCovered)
				m_outputReadinessRetargetSettleLineageGeneration = 0;
			if (settleCovered && m_videoRenderer)
			{
				m_videoRenderer->SetPostStallResetTelemetrySuppressedUntil(
					GetTickCount64() + delayMs +
						PostStallResetAdvisor::QUIET_WINDOW_MS);
			}
			DebugLog::Log(
				"Transition reset armed: renderer=%S backend=DirectShow "
				"trigger=%s generation=%u origin=automatic-retarget-settle "
				"delay=%ums scope=live-queue "
				"source=reset_after_render_restart_seconds accepted=%d "
				"request=%llu disposition=%s selected_request=%llu "
				"contributors=0x%x action=existing-auto-reset-before-post-stall-telemetry",
				static_cast<LPCTSTR>(m_activeRendererName),
				fullscreenEntry ? "fullscreen-entry" : "display-transition",
				currentGeneration, delayMs, settleCovered ? 1 : 0,
				static_cast<unsigned long long>(receipt.requestSequence),
				ResetSubmissionDispositionName(receipt.disposition),
				static_cast<unsigned long long>(receipt.selectedSequence),
				static_cast<unsigned int>(
					receipt.selectedOriginContributors));
		}
		if (completion.request.scope != RendererResetScope::LiveQueue)
			m_lastLivenessRecoveryTick = now;
		m_consecutiveStuckSeconds = 0;
		m_activeGraphRequestId.store(0, std::memory_order_release);
		m_activeGraphRequestGeneration.store(0, std::memory_order_release);
		m_activeGraphRequestStartedTick.store(0, std::memory_order_release);
		if (completion.request.scope ==
				RendererResetScope::GraphRetarget &&
			!currentSuccess)
		{
			const bool targetInvalid =
				!m_fullscreenRetargetTargetHwnd ||
				!IsWindow(m_fullscreenRetargetTargetHwnd);
			if (targetInvalid)
			{
				// The graph-owner operation could not safely target this HWND.
				// Restore the known-valid previous cover target before teardown.
				ClearFullscreenRetarget(true);
			}
			else
			{
				// The graph may still be attached to either leased HWND when
				// retarget or rollback fails. Keep the existing cover and both
				// hosts pinned until terminal renderer teardown.
				DebugLog::Log(
					"Fullscreen retarget failure remains covered through "
					"renderer teardown: target=%p previous=%p",
					m_fullscreenRetargetTargetHwnd,
					m_fullscreenRetargetPreviousTargetHwnd);
			}
		}
		if (!modelAccepted || !currentSuccess || !actions.empty())
			m_wantToRestartRenderer = true;
		UpdateState();
	}

	uint64_t earlyFullscreenSequence = 0;
#if defined(_WIN64)
	double totalMs = 0;
	bool reprime = false;
	const auto queryQueue = [&](RendererResetReason reason) {
		if (m_videoRenderer && m_rendererState == RendererState::RENDERSTATE_RENDERING &&
			!m_activeRendererIsDirectShow && !m_rendererResetTransitionActive &&
			!m_rendererRetirementPending && !m_fullscreenRetargetPending &&
			(!m_rendererFirstFrameRevealPendingGeneration ||
			 (reason == RendererResetReason::RefreshTransition &&
			  m_rendererFirstFrameRevealPendingGeneration == currentGeneration &&
			  m_rendererFirstFrameRevealTargetHwnd == m_rendererTargetHwnd &&
			  !m_rendererTransitionWindow.IsVisible() && m_videoRenderer->HasPresentedLiveFrame())) &&
			!m_wantToRestartRenderer && !m_wantToTerminate && !m_displayTransitionAwaitingRenderer &&
			m_captureDevice && m_captureDeviceVideoState && m_captureDeviceVideoState->valid &&
			m_fullscreenSettleSignal && m_captureDevice->InputSignalGeneration() == m_fullscreenSettleSignal &&
			m_fullScreenVideoWindow && m_rendererTargetHwnd == m_fullScreenVideoWindow->GetHWND())
		{
			const auto* vp = dynamic_cast<const LibplaceboPluginVideoRenderer*>(m_videoRenderer.get());
			// Poll only the passive snapshot until it can change the decision.
			// Querying Windows display paths on every timer wake is expensive.
			if (!vp || !vp->QueryFullscreenQueue(totalMs, reprime))
				return false;
			const auto& input = m_captureDeviceVideoState->displayMode;
			return reason == RendererResetReason::HostTransition ||
				(input && PresentationConfig::SameCaptureMode(input->RefreshRateHz(),
					GetActiveTargetRefreshRate(m_rendererTargetHwnd), m_fullscreenSettleHz));
		}
		return false;
	};
	if (m_refillVerification.Take(now,currentGeneration,m_rendererTargetRevision)) {
		const auto state = m_rendererResetCoordinator->GetDiagnostics();
		if (state.closed || !state.hasBinding || state.hasPending || state.selectionPrepared ||
			state.restartCoverRequired || !m_captureDevice ||
			m_captureDevice->InputSignalGeneration()!=m_fullscreenSettleSignal) {
			m_refillVerification = {};
		} else if (!state.operationActive && !state.completionPending &&
			queryQueue(m_fullscreenSettleHz > 0 ? RendererResetReason::RefreshTransition :
				RendererResetReason::HostTransition)) {
			const auto checked = GetTickCount64();
			const bool correct = reprime && m_refillVerification.CanCorrect(checked);
			const auto attempts = m_refillVerification.Attempts();
			DebugLog::Log("VP refill verification: generation=%u observed_ms=%.3f action=%s retries=%u",
				currentGeneration,totalMs,correct ? "reprime" : reprime ?
					(attempts >= 2 ? "limit" : "deadline") : "aligned", attempts);
			if (correct) {
				const auto receipt = RequestRendererReset(RendererResetReason::PostRendererStart,false,0);
				if (receipt.disposition == RendererResetCoordinator::SubmissionDisposition::Selected) {
					m_refillCorrection = receipt.requestSequence;
					m_refillVerification.Restarted(checked);
				} else m_refillVerification = {};
			} else m_refillVerification = {};
		} else if (!m_refillVerification.Next()) {
			DebugLog::Log("VP refill verification: generation=%u action=unavailable retries=%u",
				currentGeneration, m_refillVerification.Attempts());
		}
	}
	if (m_fullscreenChecks.Take(now)) {
		const auto reason = m_fullscreenSettleHz > 0 ?
			RendererResetReason::RefreshTransition : RendererResetReason::HostTransition;
		if (queryQueue(reason))
			earlyFullscreenSequence = m_fullscreenSettleRequest;
	}
#endif
	RendererResetCoordinator::SelectedReset selected;
	if (m_rendererResetCoordinator->DrainReady(now, selected, earlyFullscreenSequence))
	{
		if (selected.rendererGeneration != currentGeneration ||
			!m_videoRenderer ||
			m_rendererState != RendererState::RENDERSTATE_RENDERING)
		{
			DEBUGLOG(
				"Backend reset request ignored: requested_generation=%u "
				"current_generation=%u renderer=%S state=%d token=%llu",
				selected.rendererGeneration,
				currentGeneration,
				static_cast<LPCTSTR>(m_activeRendererName),
				static_cast<int>(m_rendererState),
				static_cast<unsigned long long>(
					selected.request.bindingToken));
			m_rendererResetCoordinator->RejectBlackAndRequireRestart(
				selected, "renderer selection is no longer usable");
			return;
		}

#if defined(_WIN64)
		if (selected.request.sequence == m_fullscreenSettleRequest) {
			const unsigned probes = m_fullscreenChecks.Count();
			m_fullscreenChecks = {};
			const bool early = selected.request.deadlineTick > now;
			DebugLog::Log("VP fullscreen checks: generation=%u request=%llu probes=%u elapsed_ms=%llu early=%d",
				currentGeneration, selected.request.sequence, probes, now - selected.request.requestedTick, int(early));
			// An early selection already has a qualified snapshot for this
			// exact request. Consume it now, including a healthy queue. A
			// busy observer at the deadline must not undo a proven start.
			const bool eligible = selected.request.reason == RendererResetReason::HostTransition ||
				selected.request.reason == RendererResetReason::RefreshTransition;
			const bool measured = eligible && (early ?
				earlyFullscreenSequence == selected.request.sequence : queryQueue(selected.request.reason));
			if (measured && !reprime &&
				m_rendererResetCoordinator->ResolveHealthyFullscreen(selected))
			{
				DebugLog::Log("VP fullscreen settle: generation=%u request=%llu action=keep_queue observed_ms=%.3f refresh_hz=%.6f",
					currentGeneration, selected.request.sequence, totalMs, m_fullscreenSettleHz);
				// A pending refresh reset itself blocks first-frame notification.
				// Now run the standard reveal checks, including startup geometry.
				if (m_rendererFirstFrameRevealPendingGeneration == currentGeneration)
					TryRevealRendererTransition(currentGeneration);
				return;
			}
			if (early)
				DebugLog::Log("VP fullscreen settle: generation=%u request=%llu action=early_reprime observed_ms=%.3f refresh_hz=%.6f",
					currentGeneration, selected.request.sequence, totalMs, m_fullscreenSettleHz);
		}
#endif
		RendererTransitionModel::Actions transitionActions;
		if (m_rendererTransitionModel.State() ==
			RendererTransitionState::AwaitingFrame)
		{
			transitionActions =
				m_rendererTransitionModel.RequestAnotherReset(
					m_rendererTransitionModel.Key());
		}
		else if (m_rendererTransitionModel.State() ==
			RendererTransitionState::BlackHeld &&
			m_rendererResetTransitionActive)
		{
			transitionActions =
				m_rendererTransitionModel.OnShieldTargetRebound(
					m_rendererTransitionModel.Key(), true);
		}
		else
		{
			transitionActions = m_rendererTransitionModel.BeginReset(
				currentGeneration, m_rendererTargetRevision);
			m_rendererResetTransitionActive =
				!transitionActions.empty();
			const RendererTransitionKey key =
				m_rendererTransitionModel.Key();
			const bool blackShown =
				!transitionActions.empty() &&
				ShowRendererTransitionBlack(
					selected.request.scope ==
						RendererResetScope::LiveQueue ?
						"live-queue-reset" :
					selected.request.scope ==
						RendererResetScope::GraphRetarget ?
						"fullscreen-retarget" : "graph-reset");
			transitionActions =
				m_rendererTransitionModel.OnShieldAcquired(
					key, blackShown);
			if (!blackShown)
			{
				m_rendererResetCoordinator->
					RejectBlackAndRequireRestart(
						selected, "transition black unavailable");
				return;
			}
		}

		const bool executeReset =
			std::any_of(
				transitionActions.begin(),
				transitionActions.end(),
				[](const RendererTransitionAction& action)
				{
					return action.type ==
						RendererTransitionActionType::ExecuteReset;
				});
		if (!executeReset)
		{
			m_rendererResetCoordinator->RejectBlackAndRequireRestart(
				selected, "transition model rejected reset");
			return;
		}

		m_transitionRevealPosted.store(false, std::memory_order_release);
		m_rendererFirstFrameRevealPendingGeneration = currentGeneration;
		m_rendererFirstFrameRevealTargetHwnd = m_rendererTargetHwnd;
		m_queueResetIgnoreEventsUntil = now + 10000;
		const RendererTransitionKey transitionKey =
			m_rendererTransitionModel.Key();
		selected.transitionToken = transitionKey.transitionToken;
		selected.targetRevision = transitionKey.targetRevision;
		const RendererResetCoordinator::StartResult start =
			m_rendererResetCoordinator->AcknowledgeBlackAndStart(
				selected, m_videoRenderer);
		if (start != RendererResetCoordinator::StartResult::Started)
		{
			m_wantToRestartRenderer = true;
			UpdateState();
			return;
		}
		m_rendererTransitionModel.OnResetStarted(
			m_rendererTransitionModel.Key());
#if defined(_WIN64)
		// Only a standalone automatic fullscreen queue reset can start
		// verification. Manual, profile, graph and combined work cancel it.
		const auto& request = selected.request;
		if (request.scope != RendererResetScope::LiveQueue || request.originContributors ||
			request.origin != RendererResetOrigin::Unspecified ||
			(request.reason != RendererResetReason::HostTransition &&
			 request.reason != RendererResetReason::RefreshTransition &&
			 request.reason != RendererResetReason::PostRendererStart))
			m_refillVerification = {};
		else if (request.sequence == m_fullscreenSettleRequest)
			m_refillVerification.Begin(request.requestedTick, now, currentGeneration, m_rendererTargetRevision);
		else if (request.sequence != m_refillCorrection)
			m_refillVerification = {};
		m_refillCorrection = 0;
#endif
		// Display events are attributable to readiness only after this exact
		// selected operation starts. Merely pending/coalesced coverage may sit
		// behind a delayed profile reset while an unrelated display event occurs.
		m_outputReadinessGraphReprimeActive =
			RendererResetPreservesReadinessDisplayMeasurement(
				selected.request.scope,
				selected.request.originContributors);
		m_activeGraphRequestId.store(
			selected.request.sequence, std::memory_order_release);
		m_activeGraphRequestGeneration.store(
			currentGeneration, std::memory_order_release);
		m_activeGraphRequestStartedTick.store(
			now, std::memory_order_release);
		DEBUGLOG(
			"Reset started: request=%llu renderer=%S generation=%u "
			"reason=%s origin=%s origin_generation=%llu "
			"contributors=0x%x scope=%s",
			static_cast<unsigned long long>(selected.request.sequence),
			static_cast<LPCTSTR>(m_activeRendererName),
			currentGeneration,
			CStringA(ToString(selected.request.reason)).GetString(),
			ResetOriginName(selected.request.origin),
			static_cast<unsigned long long>(
				selected.request.originGeneration),
			static_cast<unsigned int>(
				selected.request.originContributors),
			ResetScopeName(selected.request.scope));
	}

	const RendererResetCoordinator::Diagnostics diagnostics =
		m_rendererResetCoordinator->GetDiagnostics();
	if (m_refillVerification.Next() > now && !diagnostics.hasPending)
		SetTimer(RENDERER_RESET_MAILBOX_TIMER_ID,
			static_cast<UINT>(m_refillVerification.Next()-now), nullptr);
	if (diagnostics.hasPending)
	{
		uint64_t delay =
			diagnostics.pendingDeadlineTick > now ?
			diagnostics.pendingDeadlineTick - now : 1;
		if (m_fullscreenChecks.Next() > now &&
			(diagnostics.pendingReason == RendererResetReason::RefreshTransition ||
			 diagnostics.pendingReason == RendererResetReason::HostTransition))
			delay = std::min<uint64_t>(delay, m_fullscreenChecks.Next() - now);
		SetTimer(
			RENDERER_RESET_MAILBOX_TIMER_ID,
			static_cast<UINT>(std::min<uint64_t>(
				delay, (std::numeric_limits<UINT>::max)())),
			nullptr);
	}
}


void CVideoProcessorDlg::TryRevealRendererTransition(uint32_t generation)
{
	bool resetBlocksReveal =
		m_rendererResetCoordinator &&
		m_rendererResetCoordinator->BlocksReveal(generation);
	// Delayed post-start and post-retarget re-primes must not keep the newly
	// live renderer black while their deadlines are pending; only the reset
	// transaction itself should cover the output when it begins.
	if (resetBlocksReveal)
	{
		const RendererResetCoordinator::Diagnostics diagnostics =
			m_rendererResetCoordinator->GetDiagnostics();
		const bool delayedPostStart =
			diagnostics.pendingReason ==
				RendererResetReason::PostRendererStart ||
			diagnostics.pendingReason ==
				RendererResetReason::HostTransition ||
			diagnostics.pendingReason ==
				RendererResetReason::RendererSwitch;
		const bool delayedPostRetarget =
			diagnostics.pendingReason ==
				RendererResetReason::DisplayTransition &&
			diagnostics.pendingScope == RendererResetScope::LiveQueue;
		if (diagnostics.hasPending &&
			!diagnostics.selectionPrepared &&
			!diagnostics.operationActive &&
			(delayedPostStart || delayedPostRetarget))
		{
			resetBlocksReveal = false;
		}
	}
	const uint32_t currentGeneration =
		m_rendererGeneration.load(std::memory_order_acquire);
	const bool rendererAvailable = m_videoRenderer != nullptr;
	const bool rendererRunning =
		m_rendererState == RendererState::RENDERSTATE_RENDERING;
	const bool liveFramePresented = rendererAvailable &&
		m_videoRenderer->HasPresentedLiveFrame();
	const bool currentFrameReady =
		ConfigurationLiveApply::ShouldRetireWaitingSurfaceAfterLiveFrame(
			generation,
			reinterpret_cast<uintptr_t>(m_rendererTargetHwnd),
			m_rendererFirstFrameRevealPendingGeneration,
			reinterpret_cast<uintptr_t>(m_rendererFirstFrameRevealTargetHwnd),
			currentGeneration,
			reinterpret_cast<uintptr_t>(m_rendererTargetHwnd),
			rendererAvailable, rendererRunning, liveFramePresented,
			resetBlocksReveal, false);
	if (generation != m_transitionGeneration || !currentFrameReady)
	{
		return;
	}
	const bool coordinatedReset = m_rendererResetTransitionActive;
	// The UI timer also probes for a first frame. Once the shield has already
	// been released there is no transition work left to perform; in particular,
	// do not synchronize DWM and log another reveal on every timer tick.
	if (!m_rendererTransitionWindow.IsVisible() &&
		!m_fullscreenRetargetPending && !coordinatedReset &&
		m_rendererFirstFrameRevealPendingGeneration != generation)
	{
		return;
	}
	if (m_fullscreenRetargetPending)
	{
		const bool desiredFullscreen =
			m_rendererFullscreenCheck.GetCheck() != FALSE;
		const bool targetValid =
			m_fullscreenRetargetTargetHwnd &&
			IsWindow(m_fullscreenRetargetTargetHwnd);
		const bool generationMatches =
			m_fullscreenRetargetRendererGeneration == generation;
		if (!targetValid || !generationMatches)
		{
			DebugLog::Log(
				"Fullscreen retarget reveal rejected before frame acceptance: "
				"target=%p target_valid=%d operation_generation=%u "
				"current_generation=%u action=covered-full-rebuild",
				m_fullscreenRetargetTargetHwnd,
				targetValid ? 1 : 0,
				m_fullscreenRetargetRendererGeneration,
				generation);
			ClearFullscreenRetarget(true);
			m_wantToRestartRenderer = true;
			UpdateState();
			return;
		}
		if (FullscreenRetargetRequiresCoveredRebuild(
			m_fullscreenRetargetExiting, desiredFullscreen))
		{
			// The user reversed direction while the graph-owner transaction was
			// active. Do not expose the superseded target. Keep both HWNDs leased
			// until covered renderer teardown detaches the graph. Commands received
			// during the retarget were coalesced, so this is one rebuild toward the
			// final requested state rather than an interrupting retry.
			DebugLog::Log(
				"Fullscreen retarget superseded before reveal: "
				"completed_direction=%s desired_fullscreen=%d "
				"action=coalesced-covered-full-rebuild",
				m_fullscreenRetargetExiting ? "exit" : "enter",
				desiredFullscreen ? 1 : 0);
			m_wantToRestartRenderer = true;
			UpdateState();
			return;
		}
	}
    // Only the initial renderer-start shield waits for automatic-AR geometry.
    // Delivery, analysis, graph/queue readiness, and playback clocks keep running.
    StartupPresentation::RevealInput startupReveal;
    startupReveal.rendererGeneration = generation;
    startupReveal.now = GetTickCount64();
    startupReveal.existingFrameReady = currentFrameReady;
#if defined(_WIN64)
    const auto vpStartup = std::dynamic_pointer_cast<LibplaceboPluginVideoRenderer>(m_videoRenderer);
    if (vpStartup)
        startupReveal.queryStatus = vpStartup->GetStartupPresentationReadiness(startupReveal.snapshot);
#endif
    const auto startupDecision = m_startupPresentationRevealGate.Evaluate(startupReveal);
    if (startupDecision.reason != m_startupPresentationRevealReason) {
        m_startupPresentationRevealReason = startupDecision.reason;
        DebugLog::Log("Renderer startup geometry: generation=%u release=%d reason=%u elapsed_ms=%llu required=%d selected=%llu source_generation=%llu viewport=%llu",
            generation, startupDecision.release ? 1 : 0, static_cast<unsigned>(startupDecision.reason),
            static_cast<unsigned long long>(startupDecision.elapsedMs),
            (startupReveal.snapshot.flags & StartupPresentation::Required) ? 1 : 0,
            static_cast<unsigned long long>(startupReveal.snapshot.selectedSequence),
            static_cast<unsigned long long>(startupReveal.snapshot.sourceGeneration),
            static_cast<unsigned long long>(startupReveal.snapshot.viewportEpoch));
    }
    if (!startupDecision.release) return;

	if (coordinatedReset)
	{
		if (m_rendererTransitionModel.State() !=
				RendererTransitionState::AwaitingFrame ||
			m_rendererTransitionModel.Key().rendererGeneration !=
				generation)
		{
			return;
		}
		const RendererTransitionModel::Actions actions =
			m_rendererTransitionModel.OnFrameReady(
				m_rendererTransitionModel.Key());
		if (actions.empty() ||
			actions.front().type !=
				RendererTransitionActionType::ReleaseShield)
		{
			return;
		}
	}

	const char* evidence = m_videoRenderer->PresentedLiveFrameEvidence();
	if (m_fullscreenRetargetPending)
	{
		const bool exitingFullscreen = m_fullscreenRetargetExiting;
		const HWND completedTarget = m_fullscreenRetargetTargetHwnd;
		m_rendererTargetHwnd = completedTarget;
		if (exitingFullscreen)
			++m_rendererTargetRevision;
		DebugLog::Log(
			"Fullscreen retarget ready to reveal: renderer=%S generation=%u "
			"direction=%s target=%p total_ms=%llu",
			static_cast<LPCTSTR>(m_activeRendererName),
			generation,
			exitingFullscreen ? "exit" : "enter",
			completedTarget,
			static_cast<unsigned long long>(
				m_fullscreenRetargetStartTick > 0 ?
					GetTickCount64() -
						m_fullscreenRetargetStartTick : 0));
		ClearFullscreenRetarget(false);
		if (exitingFullscreen && m_fullScreenVideoWindow)
			FullScreenVideoWindowDestroy();
		if (exitingFullscreen)
			videoProcessorApp.RestoreDisplayTopology("fullscreen-off");
	}
	// The renderer's successful submission can still be queued behind the
	// compositor. Keep black above it through one composition boundary so
	// hiding the cover cannot briefly expose the retired surface.
	m_rendererTransitionWindow.KeepOnTop();
	const ULONGLONG compositionSyncStart = GetTickCount64();
	const HRESULT compositionSyncResult =
		m_rendererTransitionWindow.SynchronizeComposition();
	const ULONGLONG compositionSyncMs =
		GetTickCount64() - compositionSyncStart;
	const uint64_t blackDurationMs =
		m_transitionBlackStartTick > 0
			? GetTickCount64() - m_transitionBlackStartTick
			: 0;
	m_windowedVideoWindow.ShowLogo(false);
	m_rendererTransitionWindow.Hide();
	m_startupPresentationRevealGate.MarkRevealed();
	m_rendererFirstFrameRevealPendingGeneration = 0;
	m_rendererFirstFrameRevealTargetHwnd = nullptr;
	HWND configurationEditor = VisibleAssociatedConfigurationEditor();
	if (!configurationEditor)
	{
		configurationEditor = FindConfigurationEditorForCurrentInstallation();
		TrackConfigurationEditor(configurationEditor);
		configurationEditor = VisibleAssociatedConfigurationEditor();
	}
	if (configurationEditor && ::IsWindowVisible(configurationEditor))
	{
		PublishConfigurationEditorPresentationTarget(configurationEditor);
	}
	if (coordinatedReset)
	{
		const RendererTransitionModel::Actions actions =
			m_rendererTransitionModel.OnShieldReleased(
				m_rendererTransitionModel.Key(),
				!m_rendererTransitionWindow.IsVisible());
		if (!actions.empty())
		{
			m_wantToRestartRenderer = true;
			UpdateState();
		}
		else if (m_rendererTransitionModel.State() ==
			RendererTransitionState::Visible)
		{
			m_rendererResetTransitionActive = false;
		}
	}
    // Begin focus retries when the current fullscreen picture actually appears,
    // including startup that took longer than the retry window.
	if (m_rendererFullscreenCheck.GetCheck() && m_fullScreenVideoWindow &&
		m_rendererTargetHwnd == m_fullScreenVideoWindow->GetHWND())
	{
		m_fullscreenActivation.OnRevealed(
			reinterpret_cast<uintptr_t>(m_rendererTargetHwnd), generation, GetTickCount64());
		ScheduleFullscreenActivation();
	}
	DebugLog::Log(
		"Renderer transition: process=%lu generation=%u event=first-live-frame-reveal "
		"renderer=%S target=%p fullscreen_host=%p fullscreen_intent=%d "
		"evidence=%s black_ms=%llu "
		"composition_sync=0x%08lx composition_sync_ms=%llu",
		GetCurrentProcessId(),
		generation,
		static_cast<LPCTSTR>(m_activeRendererName),
		m_rendererTargetHwnd,
		m_fullScreenVideoWindow ? m_fullScreenVideoWindow->GetHWND() : nullptr,
		m_rendererFullscreenCheck.GetCheck() ? 1 : 0,
		evidence ? evidence : "unknown",
		static_cast<unsigned long long>(blackDurationMs),
		static_cast<unsigned long>(compositionSyncResult),
		static_cast<unsigned long long>(compositionSyncMs));
}


void CVideoProcessorDlg::ApplyNoUiLayout()
{
	if (!m_windowedVideoWindow.GetSafeHwnd())
		return;
	CRect outerBefore;
	GetWindowRect(&outerBefore);
	if (!m_noUiLayoutApplied)
	{
		m_normalUiChildVisibility.clear();
		for (CWnd* child = GetWindow(GW_CHILD); child;
			child = child->GetNextWindow())
		{
			m_normalUiChildVisibility.push_back({
				child->GetSafeHwnd(), child->IsWindowVisible() != FALSE });
		}
		m_normalUiWindowPlacement.length = sizeof(m_normalUiWindowPlacement);
		GetWindowPlacement(&m_normalUiWindowPlacement);
		m_normalUiMinDialogSize = m_minDialogSize;
		m_noUiLayoutApplied = true;
	}

	for (CWnd* child = GetWindow(GW_CHILD); child; child = child->GetNextWindow())
	{
		if (child->GetSafeHwnd() != m_windowedVideoWindow.GetSafeHwnd())
			child->ShowWindow(SW_HIDE);
	}

	// Video Only is a presentation toggle, not a window-mode change. Keep the
	// exact outer bounds and expand only the child video surface into the client
	// area released by the hidden controls. When fullscreen is active, leave its
	// popup/renderer target untouched.
	CRect client;
	GetClientRect(&client);
	// The fullscreen checkbox records the requested presentation mode, not the
	// active renderer target.  During startup it can already be checked while
	// the renderer is still windowed, which previously left this child at its
	// old operator-preview bounds until the user manually resized the dialog.
	// Always size the Video Only host now; an active fullscreen renderer owns a
	// separate top-level target and is not affected by this child-window move.
	const auto video = NoUiLayout::ResolveVideoBounds(
		true, client.Width(), client.Height(), {});
	m_windowedVideoWindow.ShowWindow(SW_SHOW);
	m_windowedVideoWindow.MoveWindow(
		video.x, video.y, video.width, video.height, TRUE);
	RefreshPresentationLayoutAfterSessionToggle("enter");
	CRect retainedWindowRect;
	GetWindowRect(&retainedWindowRect);
	const bool boundsRetained = NoUiLayout::PreservesOuterBounds(
		{ outerBefore.left, outerBefore.top,
			outerBefore.Width(), outerBefore.Height() },
		{ retainedWindowRect.left, retainedWindowRect.top,
			retainedWindowRect.Width(), retainedWindowRect.Height() });
	DebugLog::Log(
		"Video Only layout applied: outer=%ld,%ld %ldx%ld client=%dx%d fullscreen=%d window_bounds=%s",
		retainedWindowRect.left, retainedWindowRect.top,
		retainedWindowRect.Width(), retainedWindowRect.Height(),
		client.Width(), client.Height(),
		m_rendererFullscreenCheck.GetCheck() == BST_CHECKED ? 1 : 0,
		boundsRetained ? "retained" : "changed-unexpectedly");
}


void CVideoProcessorDlg::RestoreNormalUiLayout()
{
	if (!m_noUiLayoutApplied || !GetSafeHwnd())
		return;
	CRect outerBefore;
	GetWindowRect(&outerBefore);

	const bool initializeModern =
		m_interfaceMode == ApplicationInterface::Mode::Modern &&
		!m_modernOperatorView.GetSafeHwnd();
	if (initializeModern)
	{
		m_normalUiChildVisibility.clear();
		m_noUiLayoutApplied = false;
		InitializeModernInterface(true);
		RefreshPresentationLayoutAfterSessionToggle("exit-initialize-modern");
		StartConfigurationEditorInTray();
		DebugLog::Log(
			"Video Only layout restored: initialized=modern outer=%ld,%ld %ldx%ld window_bounds=retained fullscreen=%d",
			outerBefore.left, outerBefore.top,
			outerBefore.Width(), outerBefore.Height(),
			m_rendererFullscreenCheck.GetCheck() == BST_CHECKED ? 1 : 0);
		return;
	}

	for (const ChildVisibility& child : m_normalUiChildVisibility)
	{
		if (::IsWindow(child.hwnd))
			::ShowWindow(child.hwnd, child.visible ? SW_SHOWNA : SW_HIDE);
	}
	m_minDialogSize = m_normalUiMinDialogSize;
	// Do not restore the old WINDOWPLACEMENT here. The operator may have moved
	// the Video Only window; exiting must preserve its current outer bounds too.

	if (m_interfaceMode == ApplicationInterface::Mode::Modern)
	{
		ApplyModernLayout();
		RefreshModernStatus();
	}
	else
	{
		CRect client;
		GetClientRect(&client);
		CRect videoRect = m_initialVideoWindowRect;
		videoRect.right += std::max<LONG>(0,
			static_cast<LONG>(client.Width()) - m_initialClientSize.cx);
		videoRect.bottom += std::max<LONG>(0,
			static_cast<LONG>(client.Height()) - m_initialClientSize.cy);
		m_windowedVideoWindow.MoveWindow(&videoRect, TRUE);
		RestoreFixedDialogLayout();
	}
	RefreshPresentationLayoutAfterSessionToggle("exit");

	m_normalUiChildVisibility.clear();
	m_noUiLayoutApplied = false;
	CRect retainedWindowRect;
	GetWindowRect(&retainedWindowRect);
	const bool boundsRetained = NoUiLayout::PreservesOuterBounds(
		{ outerBefore.left, outerBefore.top,
			outerBefore.Width(), outerBefore.Height() },
		{ retainedWindowRect.left, retainedWindowRect.top,
			retainedWindowRect.Width(), retainedWindowRect.Height() });
	DebugLog::Log(
		"Video Only layout restored: outer=%ld,%ld %ldx%ld window_bounds=%s fullscreen=%d",
		retainedWindowRect.left, retainedWindowRect.top,
		retainedWindowRect.Width(), retainedWindowRect.Height(),
		boundsRetained ? "retained" : "changed-unexpectedly",
		m_rendererFullscreenCheck.GetCheck() == BST_CHECKED ? 1 : 0);
	Invalidate(FALSE);
}

void CVideoProcessorDlg::RefreshPresentationLayoutAfterSessionToggle(
	const char* phase)
{
	// A dialog WM_SIZE normally performs both host placement and the renderer's
	// backend-specific presentation resize. Video Only deliberately preserves
	// the outer window, so it does not receive WM_SIZE; complete the non-graph
	// portion of that path explicitly after moving the child host.
	const bool windowedTarget =
		m_rendererTargetHwnd == m_windowedVideoWindow.GetSafeHwnd();
	const bool rendererNotified = windowedTarget && m_videoRenderer &&
		!RendererResetOperationInProgress();
	if (rendererNotified)
		m_videoRenderer->OnSize();
	UpdateEmbeddedPreview();
	if (m_windowedVideoWindow.GetSafeHwnd())
		m_windowedVideoWindow.RedrawWindow(nullptr, nullptr,
			RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
	DebugLog::Log(
		"Video Only presentation refresh: phase=%s target=%p windowed_target=%d renderer_notified=%d graph_reset=0 renderer_reconstruction=0",
		phase ? phase : "unknown", m_rendererTargetHwnd,
		windowedTarget ? 1 : 0, rendererNotified ? 1 : 0);
}


void CVideoProcessorDlg::FullScreenVideoWindowConstruct()
{
    DisplayWindowGeometry::PhysicalCoordinates physicalCoordinates(!m_activeRendererIsDirectShow);
	assert(!m_fullScreenVideoWindow);

	HMONITOR hmon = SelectFullscreenMonitor();

	m_fullScreenVideoWindow = new FullscreenVideoWindow();
	if (!m_fullScreenVideoWindow)
		FatalError(TEXT("Failed to create full screen renderer window"));
	if (m_windowedFullScreenMode == false)
		m_fullScreenVideoWindow->Create(hmon, this->GetSafeHwnd(), !m_activeRendererIsDirectShow);
	if (m_windowedFullScreenMode == true)
		m_fullScreenVideoWindow->CreateWindowedFullscreen(hmon, this->GetSafeHwnd(), !m_activeRendererIsDirectShow);

	const HWND fullscreenHwnd = m_fullScreenVideoWindow->GetHWND();
	HWND configurationEditor = VisibleAssociatedConfigurationEditor();
	if (!configurationEditor)
	{
		configurationEditor = FindConfigurationEditorForCurrentInstallation();
		TrackConfigurationEditor(configurationEditor);
		configurationEditor = VisibleAssociatedConfigurationEditor();
	}
	if (configurationEditor && ::IsWindowVisible(configurationEditor))
	{
		PublishConfigurationEditorPresentationTarget(configurationEditor);
	}
	// The monitor may be selected correctly while a display-mode/topology race
	// leaves the new popup at a stale size.  Normalize the complete rectangle
	// before DirectShow/madVR can bind its child window; checking only the
	// monitor allows a top-left, quarter-sized presentation to become sticky.
	RECT rectBefore{};
	::GetWindowRect(fullscreenHwnd, &rectBefore);
	HMONITOR actualMonitor = MonitorFromWindow(fullscreenHwnd,
		MONITOR_DEFAULTTONULL);
	MONITORINFO monitorInfo = { sizeof(monitorInfo) };
	BOOL placed = FALSE;
	if (GetMonitorInfo(hmon, &monitorInfo))
	{
		const RECT& target = monitorInfo.rcMonitor;
		placed = ::SetWindowPos(fullscreenHwnd, nullptr,
			target.left, target.top, target.right - target.left,
			target.bottom - target.top,
			SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER |
			SWP_SHOWWINDOW);
	}
	RECT rectAfter{};
	::GetWindowRect(fullscreenHwnd, &rectAfter);
	actualMonitor = MonitorFromWindow(fullscreenHwnd, MONITOR_DEFAULTTONULL);
	DebugLog::Log(
		"Fullscreen host initial geometry: requested_monitor=%p actual_monitor=%p "
		"monitor_matched=%d placement=%d before=%ld,%ld-%ld,%ld "
		"target=%ld,%ld-%ld,%ld after=%ld,%ld-%ld,%ld",
		reinterpret_cast<void*>(hmon), reinterpret_cast<void*>(actualMonitor),
		actualMonitor == hmon ? 1 : 0, placed ? 1 : 0,
		rectBefore.left, rectBefore.top, rectBefore.right, rectBefore.bottom,
		monitorInfo.rcMonitor.left, monitorInfo.rcMonitor.top,
		monitorInfo.rcMonitor.right, monitorInfo.rcMonitor.bottom,
		rectAfter.left, rectAfter.top, rectAfter.right, rectAfter.bottom);
	m_fullScreenVideoWindow->SetShellFullscreen(m_fullscreenFlipRecovery.Preferred(),
		m_activeRendererIsDirectShow, m_windowedFullScreenMode);
    // Arm immediate-on-reveal focus, then one-second retries for ten attempts.
    // Display-change placement uses a separate timer and cannot restart retries.
	m_fullscreenActivation.Arm(GetTickCount64());
	ScheduleFullscreenActivation();
	SetTimer(FULLSCREEN_FOCUS_TIMER_ID, 5000, nullptr);
}

HMONITOR CVideoProcessorDlg::SelectFullscreenMonitor()
{
    const HMONITOR fallback = MonitorFromWindow(GetSafeHwnd(), MONITOR_DEFAULTTONEAREST);
    if (m_fullscreenMonitorName.IsEmpty()) return fallback;
    const auto monitors = DisplayMonitorInventory::Enumerate();
    const auto* selected = DisplayMonitorInventory::Resolve(monitors, m_fullscreenMonitorName.GetString());
    if (selected) return selected->handle;
    const ULONGLONG now = GetTickCount64();
    if (!m_lastFullscreenMonitorSelectionLogTick || now - m_lastFullscreenMonitorSelectionLogTick >= 5000)
    {
        m_lastFullscreenMonitorSelectionLogTick = now;
        DebugLog::Log("Fullscreen monitor unavailable or ambiguous: requested='%S'; keeping fallback placement",
            m_fullscreenMonitorName.GetString());
    }
    return fallback;
}

void CVideoProcessorDlg::ScheduleFullscreenActivation()
{
	if (!m_fullscreenActivation.Pending())
		return;
	const UINT delay = static_cast<UINT>(
		m_fullscreenActivation.DelayMs(GetTickCount64()));
	if (!SetTimer(FULLSCREEN_ACTIVATION_TIMER_ID, delay, nullptr))
		DebugLog::Log("Fullscreen focus retry: event=timer-failed error=%lu", GetLastError());
}


void CVideoProcessorDlg::FullScreenVideoWindowDestroy()
{
	assert(m_fullScreenVideoWindow);
	assert(!m_fullscreenRetargetPending);
	if (m_fullscreenRetargetPending)
		return;
	if (m_rendererTargetHwnd == m_fullScreenVideoWindow->GetHWND())
		m_rendererTargetHwnd = nullptr;
	if (!m_rendererFullscreenCheck.GetCheck())
	{
		KillTimer(FULLSCREEN_ACTIVATION_TIMER_ID);
		m_fullscreenActivation.Cancel();
	}
	StopFullscreenEdgeWatch();
	delete m_fullScreenVideoWindow;
	m_fullScreenVideoWindow = nullptr;
}


bool CVideoProcessorDlg::TryStartFullscreenRetarget()
{
	if (!m_videoRenderer ||
		m_rendererState != RendererState::RENDERSTATE_RENDERING ||
		!m_rendererResetCoordinator ||
		m_rendererRetirementPending ||
		m_fullscreenRetargetPending ||
		m_wantToRestartRenderer ||
		m_wantToTerminate ||
		RendererResetOperationInProgress() ||
		!m_activeRendererIsDirectShow ||
		m_activeRendererName.CompareNoCase(
			TEXT("DirectShow - madVR")) != 0)
	{
		return false;
	}
	const RendererResetCoordinator::Diagnostics diagnostics =
		m_rendererResetCoordinator->GetDiagnostics();
	if (diagnostics.hasPending ||
		diagnostics.selectionPrepared ||
		diagnostics.operationActive ||
		diagnostics.completionPending ||
		diagnostics.restartCoverRequired)
	{
		return false;
	}

	const bool enteringFullscreen =
		m_rendererFullscreenCheck.GetCheck() != FALSE;
	HWND targetHwnd = nullptr;
	const HWND previousTarget = m_rendererTargetHwnd;
	const uint64_t previousRevision = m_rendererTargetRevision;
	if (enteringFullscreen)
	{
		if (!m_fullScreenVideoWindow)
			FullScreenVideoWindowConstruct();
		targetHwnd = m_fullScreenVideoWindow ?
			m_fullScreenVideoWindow->GetHWND() : nullptr;
	}
	else
	{
		targetHwnd = m_windowedVideoWindow.GetSafeHwnd();
	}
	if (!targetHwnd || !IsWindow(targetHwnd) ||
		targetHwnd == previousTarget)
	{
		return false;
	}

	// Entering fullscreen must acquire black over the new top-level host before
	// madVR is retargeted. Exiting keeps the cover over the old fullscreen host
	// until the windowed target has produced current-epoch preroll.
	if (enteringFullscreen)
	{
		m_rendererTargetHwnd = targetHwnd;
		++m_rendererTargetRevision;
	}
	m_fullscreenRetargetPending = true;
	m_fullscreenRetargetTargetHwnd = targetHwnd;
	m_fullscreenRetargetPreviousTargetHwnd = previousTarget;
	m_fullscreenRetargetPreviousTargetRevision = previousRevision;
	m_fullscreenRetargetRendererGeneration =
		m_rendererGeneration.load(std::memory_order_acquire);
	m_fullscreenRetargetExiting = !enteringFullscreen;
	m_fullscreenRetargetStartTick = GetTickCount64();

	const bool accepted = m_rendererResetCoordinator->RequestUi(
		RendererResetReason::DisplayTransition,
		RendererResetScope::GraphRetarget,
		0, 0, reinterpret_cast<uintptr_t>(targetHwnd));
	if (!accepted)
	{
		m_rendererTargetHwnd = previousTarget;
		m_rendererTargetRevision = previousRevision;
		ClearFullscreenRetarget(false);
		if (enteringFullscreen && m_fullScreenVideoWindow)
			FullScreenVideoWindowDestroy();
		return false;
	}
	if (!enteringFullscreen)
	{
		// Keep the old HWND leased for rollback, but do not leave its topmost
		// fullscreen surface occluding the new windowed presentation target.
		// Otherwise madVR can accept a small preroll and then block Receive while
		// VP waits for that same Receive to prove the new target ready.
		m_rendererTargetHwnd = targetHwnd;
		++m_rendererTargetRevision;
		if (m_fullScreenVideoWindow &&
			IsWindow(m_fullScreenVideoWindow->GetHWND()))
		{
			::ShowWindow(m_fullScreenVideoWindow->GetHWND(), SW_HIDE);
		}
		DebugLog::Log(
			"Fullscreen retarget target exposed: direction=exit old=%p new=%p "
			"old_visible=%d new_visible=%d target_revision=%llu",
			previousTarget, targetHwnd,
			previousTarget && ::IsWindowVisible(previousTarget) ? 1 : 0,
			::IsWindowVisible(targetHwnd) ? 1 : 0,
			static_cast<unsigned long long>(m_rendererTargetRevision));
	}

	RECT oldClient = {};
	RECT newClient = {};
	if (previousTarget && IsWindow(previousTarget))
		::GetClientRect(previousTarget, &oldClient);
	::GetClientRect(targetHwnd, &newClient);
	DebugLog::Log(
		"Fullscreen retarget requested: renderer=%S generation=%u "
		"direction=%s old=%p new=%p target_revision=%llu "
		"old_visible=%d old_client=%ldx%ld old_parent=%p "
		"new_visible=%d new_client=%ldx%ld new_parent=%p",
		static_cast<LPCTSTR>(m_activeRendererName),
		m_rendererGeneration.load(std::memory_order_acquire),
		enteringFullscreen ? "enter" : "exit",
		previousTarget, targetHwnd,
		static_cast<unsigned long long>(m_rendererTargetRevision),
		previousTarget && ::IsWindowVisible(previousTarget) ? 1 : 0,
		oldClient.right - oldClient.left,
		oldClient.bottom - oldClient.top,
		previousTarget ? ::GetParent(previousTarget) : nullptr,
		::IsWindowVisible(targetHwnd) ? 1 : 0,
		newClient.right - newClient.left,
		newClient.bottom - newClient.top,
		::GetParent(targetHwnd));
	m_rendererFullscreenCheck.EnableWindow(FALSE);
	m_fullScreenModeCombo.EnableWindow(FALSE);
	return true;
}


void CVideoProcessorDlg::ClearFullscreenRetarget(bool restorePreviousTarget)
{
	if (restorePreviousTarget &&
		m_fullscreenRetargetPreviousTargetHwnd &&
		IsWindow(m_fullscreenRetargetPreviousTargetHwnd))
	{
		m_rendererTargetHwnd = m_fullscreenRetargetPreviousTargetHwnd;
		m_rendererTargetRevision =
			m_fullscreenRetargetPreviousTargetRevision;
		if (m_fullscreenRetargetExiting)
			::ShowWindow(m_fullscreenRetargetPreviousTargetHwnd, SW_SHOW);
	}
	m_fullscreenRetargetPending = false;
	m_fullscreenRetargetTargetHwnd = nullptr;
	m_fullscreenRetargetPreviousTargetHwnd = nullptr;
	m_fullscreenRetargetPreviousTargetRevision = 0;
	m_fullscreenRetargetRendererGeneration = 0;
	m_fullscreenRetargetExiting = false;
	m_fullscreenRetargetStartTick = 0;
	m_rendererFullscreenCheck.EnableWindow(TRUE);
	m_fullScreenModeCombo.EnableWindow(TRUE);
}


HWND CVideoProcessorDlg::GetRenderWindow()
{
	if (m_rendererFullscreenCheck.GetCheck())
	{
		// If we don't have a full screen window yet make one
		if (!m_fullScreenVideoWindow)
			FullScreenVideoWindowConstruct();

		assert(IsWindow(m_fullScreenVideoWindow->GetHWND()));
		return m_fullScreenVideoWindow->GetHWND();
	}

	assert(!m_fullScreenVideoWindow);
	assert(IsWindow(m_windowedVideoWindow));
	return m_windowedVideoWindow;
}


size_t CVideoProcessorDlg::GetRendererVideoFrameQueueSizeMax()
{
	// Note that this field is marked as numbers only so guaranteed to convert corrtectly

	CString text;
	m_rendererVideoFrameQueueSizeMaxEdit.GetWindowText(text);
	return _ttoi(text);
}


bool CVideoProcessorDlg::GetRendererVideoFrameUseQueue()
{
	return m_rendererVideoFrameUseQeueueCheck.GetCheck();
}


double CVideoProcessorDlg::GetWindowTextAsDouble(CEdit& edit)
{
	CString text;
	edit.GetWindowText(text);
	return _wtof(text);
}

std::vector<int> m_frame_offsets_by_refresh;

std::vector<int> CVideoProcessorDlg::GetFrameOffsetByRefresh() {
	return m_frameOffsetsByRefresh;
}

void CVideoProcessorDlg::SetFrameOffsetByRefresh(std::vector<int> offsets) {
	m_frameOffsetsByRefresh = offsets;
}


void CVideoProcessorDlg::UpdateTimingClockFrameOffsetAvailability()
{
	const bool alphaSelected = IsAlphaRendererSelected();
	if (alphaSelected && !m_alphaFrameOffsetDisabled)
	{
		// Alpha's FIFO is not timestamp-scheduled. Preserve the DirectShow value
		// for a later backend switch, but force the capture clock to its neutral
		// offset while Alpha owns the renderer.
        m_directShowFrameOffsetMs = m_timingClockFrameOffsetAutoCheck.GetCheck() ?
            ConfigurationLiveApply::DefaultDirectShowFrameOffsetMs : GetTimingClockFrameOffsetMs();
		SetTimingClockFrameOffsetMs(0);
		m_alphaFrameOffsetDisabled = true;
		DebugLog::Log("Alpha frame offset disabled; preserved DirectShow value=%d ms",
			m_directShowFrameOffsetMs);
	}
	else if (!alphaSelected && m_alphaFrameOffsetDisabled)
	{
        if (m_timingClockFrameOffsetAutoCheck.GetCheck())
            m_directShowFrameOffsetMs = ConfigurationLiveApply::DefaultDirectShowFrameOffsetMs;
        SetTimingClockFrameOffsetMs(m_directShowFrameOffsetMs);
		m_alphaFrameOffsetDisabled = false;
		DebugLog::Log("DirectShow frame offset restored: %d ms",
			m_directShowFrameOffsetMs);
	}

	m_timingClockFrameOffsetAutoCheck.EnableWindow(!alphaSelected);
	const bool autoOffset =
		m_timingClockFrameOffsetAutoCheck.GetCheck() == BST_CHECKED;
	m_timingClockFrameOffsetEdit.EnableWindow(!alphaSelected && !autoOffset);
	for (const UINT controlId : { IDC_STATIC_TIMING_CLOCK_FRAME_OFFSET_LABEL,
		IDC_STATIC_TIMING_CLOCK_FRAME_OFFSET_MS })
	{
		if (CWnd* label = GetDlgItem(controlId))
			label->EnableWindow(!alphaSelected);
	}
	if (m_captureDevice)
		m_captureDevice->SetFrameOffsetMs(alphaSelected ? 0 :
			GetTimingClockFrameOffsetMs());
}


int CVideoProcessorDlg::GetTimingClockFrameOffsetMs()
{
	CString text;
	m_timingClockFrameOffsetEdit.GetWindowText(text);

	// Reading the model must not rewrite the edit control. Periodic stats reads
	// otherwise reset the caret/selection while the user is typing.
	return _ttoi(text);
}


void CVideoProcessorDlg::SetTimingClockFrameOffsetMs(int timingClockFrameOffsetMs)
{
	CString cstring;
	cstring.Format(_T("%i"), timingClockFrameOffsetMs);
	m_timingClockFrameOffsetEdit.SetWindowText(cstring);
}


void CVideoProcessorDlg::UpdateTimingClockFrameOffset()
{
	if (!IsAlphaRendererSelected())
		m_directShowFrameOffsetMs = GetTimingClockFrameOffsetMs();

	if (m_captureDevice) 
		m_captureDevice->SetFrameOffsetMs(IsAlphaRendererSelected() ? 0 :
			GetTimingClockFrameOffsetMs());

	if (m_videoRenderer)
		RequestRendererReset(RendererResetReason::TimingOffsetChange, false, 0);

	DEBUGLOG("Timing clock frame offset changed; requesting live re-prime");

}


void CVideoProcessorDlg::RebuildRendererCombo()
{
	ClearRendererCombo();

	std::vector<RendererId> rendererIds;

	//
	// Get all supported renderer ids
	//

	DirectShowVideoRendererIds(rendererIds);
#if defined(_WIN64)
	if (RendererId::IsLibplaceboAvailable())
		rendererIds.push_back(RendererId::Libplacebo());
#endif

	// VP Renderer is always first; remaining eligible renderers are shown in the
	// reverse of the previous alphabetical order.
	for (const auto& rendererEntry : RendererId::OrderForDisplay(rendererIds))
	{
		RendererId* id = new RendererId(rendererEntry);

		int comboIndex = m_rendererCombo.AddString(rendererEntry.name);
		m_rendererCombo.SetItemData(comboIndex, reinterpret_cast<DWORD_PTR>(id));
		DEBUGLOG("Renderer order: render.%d = %S",
			comboIndex + 1,
			rendererEntry.name.GetString());

		if (rendererEntry.MatchesConfiguredName(m_defaultRendererName))
			m_rendererCombo.SetCurSel(comboIndex);
	}
	if (ConfigurationLiveApply::ShouldSelectFirstDiscoveredValue(
			!m_defaultRendererName.IsEmpty(), m_rendererCombo.GetCurSel(),
			m_rendererCombo.GetCount()))
	{
		m_rendererCombo.SetCurSel(0);
		CString selected;
		m_rendererCombo.GetLBText(0, selected);
		DebugLog::Log(
			"Renderer selection omitted: using first discovered renderer '%S'",
			selected.GetString());
	}
}


void CVideoProcessorDlg::ClearRendererCombo()
{
	for (int i = 0; i < m_rendererCombo.GetCount(); i++)
	{
		delete reinterpret_cast<RendererId*>(m_rendererCombo.GetItemData(i));
	}

	m_rendererCombo.ResetContent();
}


bool CVideoProcessorDlg::IsNewLldvModeSelected()
{
	if (m_hdrColorspaceCombo.GetCurSel() < 0 || m_hdrLuminanceCombo.GetCurSel() < 0)
		return false;

	return
		static_cast<HdrColorspaceOptions>(m_hdrColorspaceCombo.GetItemData(m_hdrColorspaceCombo.GetCurSel())) ==
			HdrColorspaceOptions::HDR_COLORSPACE_FOLLOW_INPUT_LLDV &&
		static_cast<HdrLuminanceOptions>(m_hdrLuminanceCombo.GetItemData(m_hdrLuminanceCombo.GetCurSel())) ==
			HdrLuminanceOptions::HDR_LUMINANCE_FOLLOW_INPUT_LLDV;
}

bool CVideoProcessorDlg::UpdateNewLldvCandidate()
{
	if (!m_useNewLldvHeuristic || !m_captureDeviceVideoState || !m_captureDeviceVideoState->valid)
	{
		m_newLldvCandidateActive = false;
		m_newLldvCandidateConfirmed = false;
		m_newLldvCandidateSince = 0;
		return false;
	}

	const bool isCandidate =
		!m_captureDeviceVideoState->exactSignal &&
		m_captureDeviceVideoState->colorspace == ColorSpace::BT_2020 &&
		m_captureDeviceVideoState->eotf == EOTF::SDR &&
		!m_captureDeviceVideoState->hdrData;

	if (!isCandidate)
	{
		if (m_newLldvCandidateActive)
		{
			if (m_newLldvCandidateConfirmed)
			{
				DebugLog::Log(
					"New LLDV heuristic: confirmed LLDV input ended; capture state is now %s / %s",
					CStringA(ToString(m_captureDeviceVideoState->eotf)).GetString(),
					CStringA(ToString(m_captureDeviceVideoState->colorspace)).GetString());
			}
			else
			{
				DebugLog::Log(
					"New LLDV heuristic: BT.2020/SDR candidate cleared before confirmation");
			}
		}

		m_newLldvCandidateActive = false;
		m_newLldvCandidateConfirmed = false;
		m_newLldvCandidateSince = 0;
		return false;
	}

	const DWORD now = GetTickCount();
	if (!m_newLldvCandidateActive)
	{
		m_newLldvCandidateActive = true;
		m_newLldvCandidateSince = now;
		DebugLog::Log("New LLDV heuristic: BT.2020/SDR candidate seen; waiting 1500ms before treating it as LLDV");
		return false;
	}

	if (!m_newLldvCandidateConfirmed && now - m_newLldvCandidateSince >= 1500)
	{
		m_newLldvCandidateConfirmed = true;
		DebugLog::Log("New LLDV heuristic: BT.2020/SDR candidate confirmed after stabilization period");
		return true;
	}

	return false;
}

bool CVideoProcessorDlg::PushRendererVideoState()
{
    if (!m_videoRenderer || m_rendererState == RendererState::RENDERSTATE_STOPPING)
    {
        m_osdAcceptedInputColor.Reset();
        return false;
    }
    VideoStateComPtr submitted = m_builtVideoState;
    m_osdAcceptedInputColor.Reset();
    const bool accepted = m_videoRenderer->OnVideoState(submitted);
    m_osdAcceptedInputColor.Publish(submitted, accepted);
    return accepted;
}

bool CVideoProcessorDlg::BuildPushVideoState()
{
	const bool hadPreviousEffectiveState =
		m_builtVideoState && m_builtVideoState->valid;
	const EOTF previousEffectiveEotf = hadPreviousEffectiveState
		? m_builtVideoState->eotf
		: EOTF::UNKNOWN;
	const ColorSpace previousEffectiveColorSpace = hadPreviousEffectiveState
		? m_builtVideoState->colorspace
		: ColorSpace::UNKNOWN;

	VideoStateComPtr videoState = new VideoState(*m_captureDeviceVideoState);
	if (!videoState)
		throw std::runtime_error("Failed to alloc VideoStateComPtr");

	//
	// Alterations
	//

	// Legacy HDFury firmware/DeckLink combinations exposed LLDV as BT.2020 +
	// PQ without static HDR metadata. Current Vertex2 + DeckLink combinations
	// can expose the fixed custom HDR block used by the documented VP workflow:
	// mastering 0..1000 nits and MaxCLL/MaxFALL 1000. Recognize both forms so
	// Follow input (LLDV) can replace the synthetic block with VP's configured
	// values. The exact signature prevents ordinary HDR10 metadata from being
	// reinterpreted merely because it is PQ/BT.2020.
	const HDRData* rawHdrData = m_captureDeviceVideoState->hdrData.get();
	const bool hasVertex2CustomHdrSignature = rawHdrData &&
		rawHdrData->maxCll == 1000.0 &&
		rawHdrData->maxFall == 1000.0 &&
		rawHdrData->masteringDisplayMinLuminance == 0.0 &&
		rawHdrData->masteringDisplayMaxLuminance == 1000.0;
	const bool isLegacyHDFuryLLDV =
		m_captureDeviceVideoState->colorspace == ColorSpace::BT_2020 &&
		m_captureDeviceVideoState->eotf == EOTF::PQ &&
		(!rawHdrData || hasVertex2CustomHdrSignature);
	DebugLog::Log(
		"LLDV state trace: raw_eotf=%s raw_colorspace=%s raw_hdr=%d raw_values=%g/%g/%g/%g vertex2_signature=%d lldv_modes_selected=%d newlldv=%d legacy_match=%d",
		CStringA(ToString(m_captureDeviceVideoState->eotf)).GetString(),
		CStringA(ToString(m_captureDeviceVideoState->colorspace)).GetString(),
		rawHdrData ? 1 : 0,
		rawHdrData ? rawHdrData->maxCll : -1.0,
		rawHdrData ? rawHdrData->maxFall : -1.0,
		rawHdrData ? rawHdrData->masteringDisplayMinLuminance : -1.0,
		rawHdrData ? rawHdrData->masteringDisplayMaxLuminance : -1.0,
		hasVertex2CustomHdrSignature ? 1 : 0,
		IsNewLldvModeSelected() ? 1 : 0,
		m_useNewLldvHeuristic ? 1 : 0,
		isLegacyHDFuryLLDV ? 1 : 0);

	// New behavior: DeckLink reports LLDV as BT.2020 + SDR without static HDR
	// metadata.  There is no exposed VSIF to prove this, so only apply the
	// heuristic when explicitly enabled, the user selected both LLDV follow
	// modes, and the candidate has remained stable for 1.5 seconds.
	const bool enableDolbyVisionTunnel = m_profileDolbyVisionTunnelOverride >= 0
		? m_profileDolbyVisionTunnelOverride != 0 : m_enableDolbyVisionTunnel;
	const bool isHDFuryLLDV = m_profileDolbyVisionTunnelOverride != 1 &&
		!m_captureDeviceVideoState->exactSignal &&
		(m_useNewLldvHeuristic
			? (m_newLldvCandidateConfirmed && IsNewLldvModeSelected())
			: isLegacyHDFuryLLDV);
	const std::string rawEotf =
		CStringA(ToString(m_captureDeviceVideoState->eotf)).GetString();
	const std::string rawColorspace =
		CStringA(ToString(m_captureDeviceVideoState->colorspace)).GetString();
	std::string lldvDecisionReason;
	if (!m_captureDeviceVideoState->valid)
	{
		lldvDecisionReason = "rejected: capture state is invalid";
	}
	else if (m_captureDeviceVideoState->exactSignal)
	{
		lldvDecisionReason = "rejected: the source states its signal exactly";
	}
	else if (m_useNewLldvHeuristic)
	{
		if (!IsNewLldvModeSelected())
			lldvDecisionReason =
				"rejected: newlldv requires both Follow input (LLDV) modes";
		else if (isHDFuryLLDV)
			lldvDecisionReason = "new-match: stabilized BT.2020 + SDR candidate";
		else if (m_captureDeviceVideoState->colorspace == ColorSpace::BT_2020 &&
			m_captureDeviceVideoState->eotf == EOTF::SDR && !rawHdrData)
			lldvDecisionReason = "new-candidate-waiting: stabilization not complete";
		else
			lldvDecisionReason =
				"rejected: newlldv expects BT.2020 + SDR without static HDR metadata";
	}
	else if (isLegacyHDFuryLLDV)
	{
		lldvDecisionReason = hasVertex2CustomHdrSignature
			? "classic-match: Vertex2 custom HDR signature"
			: "classic-match: BT.2020 + PQ without static HDR metadata";
	}
	else if (m_captureDeviceVideoState->colorspace != ColorSpace::BT_2020)
	{
		lldvDecisionReason = "rejected: colorspace is not BT.2020";
	}
	else if (m_captureDeviceVideoState->eotf != EOTF::PQ)
	{
		lldvDecisionReason = "rejected: EOTF is not PQ";
	}
	else
	{
		lldvDecisionReason =
			"rejected: static HDR metadata is not the Vertex2 LLDV signature";
	}

	const std::string lldvDecisionDiagnostic =
		"LLDV decision: " + lldvDecisionReason +
		" raw_eotf=" + rawEotf +
		" raw_colorspace=" + rawColorspace +
		" raw_hdr=" + (rawHdrData ? "1" : "0") +
		" newlldv=" + (m_useNewLldvHeuristic ? "1" : "0") +
		" lldv_modes_selected=" + (IsNewLldvModeSelected() ? "1" : "0");
	if (lldvDecisionDiagnostic != m_lastLldvDecisionDiagnostic)
	{
		DebugLog::Log("%s", lldvDecisionDiagnostic.c_str());
		m_lastLldvDecisionDiagnostic = lldvDecisionDiagnostic;
	}
	if (!isHDFuryLLDV && m_lldvDiagnosticWasApplied)
	{
		DebugLog::Log("LLDV ended: reason=%s raw_eotf=%s raw_colorspace=%s",
			lldvDecisionReason.c_str(), rawEotf.c_str(), rawColorspace.c_str());
	}
	m_lldvDiagnosticWasApplied = isHDFuryLLDV;

	if (m_useNewLldvHeuristic && isHDFuryLLDV)
		videoState->eotf = EOTF::PQ;

	// Change container colorspace
	int i = m_colorspaceContainerCombo.GetCurSel();
	ColorSpace colorSpace = (ColorSpace)m_colorspaceContainerCombo.GetItemData(i);
	if (colorSpace != ColorSpace::UNKNOWN)
		videoState->colorspace = colorSpace;

	// Change HDR primaries if requested
	{
		ColorSpace hdrColorSpace = ColorSpace::UNKNOWN;

		i = m_hdrColorspaceCombo.GetCurSel();
		switch ((HdrColorspaceOptions)m_hdrColorspaceCombo.GetItemData(i))
		{
			// No need to do anything
			case HdrColorspaceOptions::HDR_COLORSPACE_FOLLOW_INPUT:
				break;

			// Special mode where if there is an input, but there are no HDR settings
			// we force the HDR settings for that colorspace
			case HdrColorspaceOptions::HDR_COLORSPACE_FOLLOW_INPUT_LLDV:
				if (isHDFuryLLDV)
					hdrColorSpace = videoState->colorspace;
				break;

			// Translate container's colorspace to XY coordinates
			case HdrColorspaceOptions::HDR_COLORSPACE_FOLLOW_CONTAINER:
				hdrColorSpace = videoState->colorspace;
				break;

			case HdrColorspaceOptions::HDR_COLORSPACE_BT2020:
				hdrColorSpace = ColorSpace::BT_2020;
				break;

			case HdrColorspaceOptions::HDR_COLORSPACE_P3:
				hdrColorSpace = ColorSpace::P3_D65;  // They're all the same from the XY perspective
				break;

			case HdrColorspaceOptions::HDR_COLORSPACE_REC709:
				hdrColorSpace = ColorSpace::REC_709;
				break;

			default:
				throw std::runtime_error("Unknown HdrColorspaceOptions");
		}

		if (hdrColorSpace != ColorSpace::UNKNOWN)
		{
			if (!videoState->hdrData)
				videoState->hdrData = std::make_shared<HDRData>();

			videoState->hdrData->displayPrimaryRedX = ColorSpaceToCie1931RedX(hdrColorSpace);
			videoState->hdrData->displayPrimaryRedY = ColorSpaceToCie1931RedY(hdrColorSpace);
			videoState->hdrData->displayPrimaryGreenX = ColorSpaceToCie1931GreenX(hdrColorSpace);
			videoState->hdrData->displayPrimaryGreenY = ColorSpaceToCie1931GreenY(hdrColorSpace);
			videoState->hdrData->displayPrimaryBlueX = ColorSpaceToCie1931BlueX(hdrColorSpace);
			videoState->hdrData->displayPrimaryBlueY = ColorSpaceToCie1931BlueY(hdrColorSpace);
			videoState->hdrData->whitePointX = ColorSpaceToCie1931WpX(hdrColorSpace);
			videoState->hdrData->whitePointY = ColorSpaceToCie1931WpY(hdrColorSpace);
		}
	}

	// Change HDR lumiance if available and requested
	i = m_hdrLuminanceCombo.GetCurSel();
	switch ((HdrLuminanceOptions)m_hdrLuminanceCombo.GetItemData(i))
	{
		// No need to do anything
		case HdrLuminanceOptions::HDR_LUMINANCE_FOLLOW_INPUT:
			break;

		case HdrLuminanceOptions::HDR_LUMINANCE_FOLLOW_INPUT_LLDV:

			if (isHDFuryLLDV)
			{
				if (!videoState->hdrData)
					videoState->hdrData = std::make_shared<HDRData>();

				const RendererProfileConfig::LldvMetadata lldvDefaults =
					RendererProfileConfig::DefaultLldvMetadata(
						m_useNewLldvHeuristic);
				// Resolve against the runtime snapshot used for this effective state.
				// The cached members are retained for change detection/restart
				// scheduling, but renderer lifecycle publication can replace the
				// profile snapshot before another capture notification arrives. Reading
				// the authoritative snapshot here prevents a newly saved singleton
				// [lldv] section from falling back to the legacy hard-coded values.
				const auto activeProfileSnapshot =
					m_profileRuntime.GetSnapshot();
				const auto* activeLldv = activeProfileSnapshot ?
					&activeProfileSnapshot->lldv : nullptr;
				const double profileMaxCll =
					activeLldv && activeLldv->hasMaxCll ?
						activeLldv->maxCll : -1.0;
				const double profileMaxFall =
					activeLldv && activeLldv->hasMaxFall ?
						activeLldv->maxFall : -1.0;
				const double profileMasteringMin =
					activeLldv && activeLldv->hasMasteringMinLuminance ?
						activeLldv->masteringMinLuminance : -1.0;
				const double profileMasteringMax =
					activeLldv && activeLldv->hasMasteringMaxLuminance ?
						activeLldv->masteringMaxLuminance : -1.0;
				auto resolveLldvValue = [](double commandLineValue,
					double profileValue, double fallback, bool strictlyPositive)
				{
					const bool hasCommandLineValue = strictlyPositive ?
						commandLineValue > 0.0 : commandLineValue >= 0.0;
					if (hasCommandLineValue)
						return commandLineValue;
					const bool hasProfileValue = strictlyPositive ?
						profileValue > 0.0 : profileValue >= 0.0;
					return hasProfileValue ? profileValue : fallback;
				};
				videoState->hdrData->maxCll = resolveLldvValue(
					m_lldvMaxCllOverride, profileMaxCll,
					lldvDefaults.maxCll, false);
				videoState->hdrData->maxFall = resolveLldvValue(
					m_lldvMaxFallOverride, profileMaxFall,
					lldvDefaults.maxFall, false);
				videoState->hdrData->masteringDisplayMinLuminance =
					resolveLldvValue(m_lldvMasteringMinLuminanceOverride,
						profileMasteringMin,
						lldvDefaults.masteringMinLuminance, false);
				videoState->hdrData->masteringDisplayMaxLuminance =
					resolveLldvValue(m_lldvMasteringMaxLuminanceOverride,
						profileMasteringMax,
						lldvDefaults.masteringMaxLuminance, true);
				DebugLog::Log(
					"LLDV effective metadata: profile=%s command_line=%g/%g/%g/%g profile_values=%g/%g/%g/%g defaults=%g/%g/%g/%g effective=%g/%g/%g/%g",
					!activeLldv || activeLldv->profile.empty() ? "(none)" :
						activeLldv->profile.c_str(),
					m_lldvMaxCllOverride, m_lldvMaxFallOverride,
					m_lldvMasteringMinLuminanceOverride,
					m_lldvMasteringMaxLuminanceOverride,
					profileMaxCll, profileMaxFall, profileMasteringMin,
					profileMasteringMax, lldvDefaults.maxCll,
					lldvDefaults.maxFall, lldvDefaults.masteringMinLuminance,
					lldvDefaults.masteringMaxLuminance,
					videoState->hdrData->maxCll, videoState->hdrData->maxFall,
					videoState->hdrData->masteringDisplayMinLuminance,
					videoState->hdrData->masteringDisplayMaxLuminance);
			}
			break;


		// Take what the user has inputted
		case HdrLuminanceOptions::HDR_LUMINANCE_USER:

			if (!videoState->hdrData)
				videoState->hdrData = std::make_shared<HDRData>();

			videoState->hdrData->maxCll = GetWindowTextAsDouble(m_hdrLuminanceMaxCll);
			videoState->hdrData->maxFall = GetWindowTextAsDouble(m_hdrLuminanceMaxFall);
			videoState->hdrData->masteringDisplayMinLuminance = GetWindowTextAsDouble(m_hdrLuminanceMasterMin);
			videoState->hdrData->masteringDisplayMaxLuminance = GetWindowTextAsDouble(m_hdrLuminanceMasterMax);
			break;

		default:
			throw std::runtime_error("Unknown HdrLuminanceOptions");
	}

	// The opt-in path accepts byte-preserving raw RGB8 tunnel layouts.
	// DeckLink reports the tunnel's wrapper as SDR/Rec.709, so use the
	// recovered picture's PQ/BT.2020 state for output negotiation.
	const int rendererIndex = m_rendererCombo.GetCurSel();
	const RendererId* rendererId = rendererIndex >= 0 ?
		reinterpret_cast<const RendererId*>(
			m_rendererCombo.GetItemData(rendererIndex)) : nullptr;
	if (m_captureDevice) m_captureDevice->SetRawRgbTunnelCapture(enableDolbyVisionTunnel &&
        rendererId && rendererId->backend == RendererBackend::LIBPLACEBO);
    const bool nativeP210Allowed = rendererId &&
        rendererId->backend == RendererBackend::LIBPLACEBO &&
        m_vpRendererVideoConversionOverride == VideoConversionOverride::VIDEOCONVERSION_NONE;
    if (m_captureDevice) m_captureDevice->SetNativeP210Capture(nativeP210Allowed);
    if ((videoState->videoFrameEncoding == VideoFrameEncoding::P210 ||
        videoState->videoFrameEncoding == VideoFrameEncoding::P010) && !nativeP210Allowed)
    {
        // Do not hand the previous consumer's planar layout to a legacy or
        // forced-P010 renderer while the capture thread negotiates v210.
        videoState->valid = false;
        m_builtVideoState = videoState;
        DebugLog::Log("Native P210 capture: waiting for compatible v210 delivery");
        return PushRendererVideoState();
    }
	videoState->dolbyVisionTunnel = DolbyVisionTunnelCanEnable(
        enableDolbyVisionTunnel,
        rendererId && rendererId->backend == RendererBackend::LIBPLACEBO,
        *m_captureDeviceVideoState);
	if (videoState->dolbyVisionTunnel)
	{
		videoState->eotf = EOTF::PQ;
		videoState->colorspace = ColorSpace::BT_2020;
		if (!videoState->hdrData)
			videoState->hdrData = std::make_shared<HDRData>();
		auto& hdr = *videoState->hdrData;
		if (hdr.displayPrimaryRedX <= 0 || hdr.displayPrimaryGreenX <= 0 ||
			hdr.displayPrimaryBlueX <= 0 || hdr.whitePointX <= 0)
		{
			hdr.displayPrimaryRedX = ColorSpaceToCie1931RedX(ColorSpace::BT_2020);
			hdr.displayPrimaryRedY = ColorSpaceToCie1931RedY(ColorSpace::BT_2020);
			hdr.displayPrimaryGreenX = ColorSpaceToCie1931GreenX(ColorSpace::BT_2020);
			hdr.displayPrimaryGreenY = ColorSpaceToCie1931GreenY(ColorSpace::BT_2020);
			hdr.displayPrimaryBlueX = ColorSpaceToCie1931BlueX(ColorSpace::BT_2020);
			hdr.displayPrimaryBlueY = ColorSpaceToCie1931BlueY(ColorSpace::BT_2020);
			hdr.whitePointX = ColorSpaceToCie1931WpX(ColorSpace::BT_2020);
			hdr.whitePointY = ColorSpaceToCie1931WpY(ColorSpace::BT_2020);
			// The renderer's assume_p3_mastering rule may replace this fill.
			hdr.primariesFilledByVp = true;
		}
		if (hdr.masteringDisplayMaxLuminance <= 0)
			hdr.masteringDisplayMaxLuminance = 1000;
		if (hdr.maxCll <= 0)
			hdr.maxCll = 1000;
		if (hdr.maxFall <= 0)
			hdr.maxFall = 1000;
		DebugLog::Log("Dolby Vision RGB tunnel: effective source %s/12-bit 4:2:2 PQ BT.2020",
			CStringA(ToString(videoState->videoFrameEncoding)).GetString());
	}
	else if (enableDolbyVisionTunnel)
		DebugLog::Log("Dolby Vision RGB tunnel: requires VP Renderer and byte-preserving ARGB/BGRA/R210 SDR capture (bytes_preserved=%d)",
			m_captureDeviceVideoState->rgbTunnelBytesPreserved ? 1 : 0);

	m_builtVideoState = videoState;
	m_lastEffectiveEotf = m_builtVideoState->eotf;
	const auto logLldvEffectiveState = [this, &rawEotf, &rawColorspace,
		isHDFuryLLDV](const char* rendererResult)
	{
		if (!isHDFuryLLDV)
			return;

		const HDRData* effectiveHdrData = m_builtVideoState->hdrData.get();
		const std::string diagnostic =
			std::string("LLDV applied: path=") +
			(m_useNewLldvHeuristic ? "new" : "classic") +
			" raw=" + rawColorspace + "/" + rawEotf +
			" effective=" +
			std::string(CStringA(ToString(m_builtVideoState->colorspace)).GetString()) +
			"/" +
			std::string(CStringA(ToString(m_builtVideoState->eotf)).GetString()) +
			" effective_hdr=" + (effectiveHdrData ? "1" : "0") +
			" effective_values=" +
			std::to_string(effectiveHdrData ? effectiveHdrData->maxCll : -1.0) + "/" +
			std::to_string(effectiveHdrData ? effectiveHdrData->maxFall : -1.0) + "/" +
			std::to_string(effectiveHdrData ? effectiveHdrData->masteringDisplayMinLuminance : -1.0) + "/" +
			std::to_string(effectiveHdrData ? effectiveHdrData->masteringDisplayMaxLuminance : -1.0) +
			" renderer=" + rendererResult;
		if (diagnostic != m_lastLldvEffectiveDiagnostic)
		{
			DebugLog::Log("%s", diagnostic.c_str());
			m_lastLldvEffectiveDiagnostic = diagnostic;
		}
	};

	UnifiedProfileRuntime::RefreshResult profileRefresh;
	std::string profileError;
	const bool profileSourceContextAvailable = videoState && videoState->valid;
	if (m_profileRuntime.IsInitialized() &&
		!m_profileRuntime.Refresh(GetUnifiedProfileSourceLookup(),
			profileSourceContextAvailable, profileRefresh, profileError))
	{
		DebugLog::Log("Unified profile refresh failed: %s",
			profileError.c_str());
	}
	else if (m_profileRuntime.IsInitialized())
	{
		// Status is published independently of the renderer backend. Display and
		// viewport profiles apply to both alpha and non-alpha renderers.
		PublishActiveProfileStatus();
		if (profileRefresh.deferred)
		{
			if (!m_profileSourceContextDeferred)
			{
				const auto snapshot = m_profileRuntime.GetSnapshot();
				DebugLog::Log(
					"Unified profile source refresh deferred: capture state is invalid; retained queue=%s generation=%llu",
					snapshot && !snapshot->queue.profile.empty() ?
						snapshot->queue.profile.c_str() : "(none)",
					static_cast<unsigned long long>(
						snapshot ? snapshot->generation : 0));
				m_profileSourceContextDeferred = true;
			}
		}
		else
			m_profileSourceContextDeferred = false;
		if (profileRefresh.changed &&
			m_rendererState != RendererState::RENDERSTATE_STOPPING)
		{
			ApplyUnifiedProfileSnapshot(profileRefresh.snapshot, true);
			ScheduleUnifiedProfileActions(profileRefresh.actions);
		}
	}
	

	//
	// GUI
	//

	if (videoState->valid)
	{
		m_videoValidText.SetWindowText(_T("Yes"));
		m_videoDisplayModeText.SetWindowText(videoState->displayMode->ToString());
		m_videoPixelFormatText.SetWindowText(ToString(videoState->videoFrameEncoding));
		m_videoEotfText.SetWindowText(ToString(videoState->eotf));
		m_videoColorSpaceText.SetWindowText(ToString(videoState->colorspace));
	}
	else
	{
		m_videoValidText.SetWindowText(_T("No"));
		m_videoDisplayModeText.SetWindowText(_T(""));
		m_videoPixelFormatText.SetWindowText(_T(""));
		m_videoEotfText.SetWindowText(_T(""));
		m_videoColorSpaceText.SetWindowText(_T(""));
	}

	if (videoState->valid)
	{
		m_colorspaceCie1931xy.SetColorSpace(videoState->colorspace);
	}
	else
	{
		m_colorspaceCie1931xy.SetColorSpace(ColorSpace::UNKNOWN);
	}

	m_colorspaceCie1931xy.SetHDRData(videoState->hdrData);

	if (videoState->valid && videoState->hdrData)
	{
		const HDRData hdrData = *(videoState->hdrData);

		m_hdrLuminanceMaxCll.SetWindowText(
			FormatHdrLuminance(hdrData.maxCll));
		m_hdrLuminanceMaxFall.SetWindowText(
			FormatHdrLuminance(hdrData.maxFall));
		m_hdrLuminanceMasterMin.SetWindowText(
			FormatHdrLuminance(hdrData.masteringDisplayMinLuminance));
		m_hdrLuminanceMasterMax.SetWindowText(
			FormatHdrLuminance(hdrData.masteringDisplayMaxLuminance));

		m_hdrColorspaceREdit.SetWindowTextW(
			CieXYToString(hdrData.displayPrimaryRedX, hdrData.displayPrimaryRedY));

		m_hdrColorspaceGEdit.SetWindowTextW(
			CieXYToString(hdrData.displayPrimaryGreenX, hdrData.displayPrimaryGreenY));

		m_hdrColorspaceBEdit.SetWindowTextW(
			CieXYToString(hdrData.displayPrimaryBlueX, hdrData.displayPrimaryBlueY));

		m_hdrColorspaceWPEdit.SetWindowTextW(
			CieXYToString(hdrData.whitePointX, hdrData.whitePointY));
	}
	else
	{
		m_hdrLuminanceMaxCll.SetWindowText(_T(""));
		m_hdrLuminanceMaxFall.SetWindowText(_T(""));
		m_hdrLuminanceMasterMin.SetWindowText(_T(""));
		m_hdrLuminanceMasterMax.SetWindowText(_T("")) ;

		m_hdrColorspaceREdit.SetWindowTextW(_T(""));
		m_hdrColorspaceGEdit.SetWindowTextW(_T(""));
		m_hdrColorspaceBEdit.SetWindowTextW(_T(""));
		m_hdrColorspaceWPEdit.SetWindowTextW(_T(""));
	}

	//
	// Push
	//

	// During asynchronous graph teardown the existing renderer can no longer
	// consume updates.  Retain the newly built state for the replacement graph
	// without queuing a second restart.
	if (m_videoRenderer && m_rendererState == RendererState::RENDERSTATE_STOPPING)
	{
		DbgLog((LOG_TRACE, 1,
			TEXT("CVideoProcessorDlg::BuildPushVideoState(): Renderer stopping; state retained for next graph")));
		m_osdAcceptedInputColor.Reset();
		logLldvEffectiveState("state-retained-while-stopping");
		return true;
	}

	// Push to renderer if available
	if (m_videoRenderer)
	{
		const bool rendererAcceptedState =
			PushRendererVideoState();
		PublishActiveProfileStatus();

		if (!rendererAcceptedState)
		{
			DbgLog((LOG_TRACE, 1,
				TEXT("CVideoProcessorDlg::BuildPushVideoState(): Renderer rejected effective state %s/%s -> %s/%s"),
				ToString(previousEffectiveEotf),
				ToString(previousEffectiveColorSpace),
				ToString(m_builtVideoState->eotf),
				ToString(m_builtVideoState->colorspace)));
			DebugLog::Log(
				"Renderer rejected effective video state %s / %s -> %s / %s; renderer update required",
				CStringA(ToString(previousEffectiveEotf)).GetString(),
				CStringA(ToString(previousEffectiveColorSpace)).GetString(),
				CStringA(ToString(m_builtVideoState->eotf)).GetString(),
				CStringA(ToString(m_builtVideoState->colorspace)).GetString());
		}
		logLldvEffectiveState(rendererAcceptedState ? "accepted" : "rejected");

		return rendererAcceptedState;
	}
	else
	{
		DbgLog((LOG_TRACE, 1,
			TEXT("CVideoProcessorDlg::BuildPushVideoState(): Renderer unavailable; state retained for next graph")));
		m_osdAcceptedInputColor.Reset();
		logLldvEffectiveState("state-retained-renderer-unavailable");
		return true;
	}
}

DisplayRuleExpression::ValueLookup
CVideoProcessorDlg::GetUnifiedProfileSourceLookup()
{
	const DisplayRuleExpression::ValueLookup sourceValues =
		StateVariables::VideoStateLookup(m_builtVideoState);
	CString rendererName = m_activeRendererName;
	const int selectedRenderer = m_rendererCombo.GetCurSel();
	if (selectedRenderer >= 0)
		m_rendererCombo.GetLBText(selectedRenderer, rendererName);

	HWND displayWindow = nullptr;
	if (m_fullScreenVideoWindow &&
		IsWindow(m_fullScreenVideoWindow->GetHWND()))
	{
		displayWindow = m_fullScreenVideoWindow->GetHWND();
	}
	else if (m_windowedVideoWindow.GetSafeHwnd())
	{
		displayWindow = m_windowedVideoWindow.GetSafeHwnd();
	}
	else
	{
		displayWindow = GetSafeHwnd();
	}
	const double actualRefreshRate = GetActiveTargetRefreshRate(displayWindow);
	const std::string renderer = CStringA(rendererName).GetString();
	return [sourceValues, renderer, actualRefreshRate](const std::string& name,
		std::string& value)
	{
		if (name == "renderer")
		{
			if (renderer.empty()) return false;
			value = renderer;
			return true;
		}
		if (name == "actual_refresh")
		{
			if (actualRefreshRate <= 0.0) return false;
			std::ostringstream refresh;
			refresh.imbue(std::locale::classic());
			refresh.precision(17);
			refresh << actualRefreshRate;
			value = refresh.str();
			return true;
		}
		return sourceValues(name, value);
	};
}

void CVideoProcessorDlg::RefreshUnifiedProfilesForRuleContext(
	const char* reason)
{
	if (!m_profileRuntime.IsInitialized())
		return;

	const auto previousSnapshot = m_profileRuntime.GetSnapshot();
	UnifiedProfileRuntime::RefreshResult result;
	std::string error;
	const bool sourceContextAvailable = m_builtVideoState && m_builtVideoState->valid;
	if (!m_profileRuntime.Refresh(GetUnifiedProfileSourceLookup(),
		sourceContextAvailable, result, error))
	{
		DebugLog::Log("Unified profile rule-context refresh failed: reason=%s detail=%s",
			reason ? reason : "unknown", error.c_str());
		return;
	}
	if (result.deferred)
	{
		if (!m_profileSourceContextDeferred)
		{
			DebugLog::Log(
				"Unified profile rule-context refresh deferred: reason=%s capture state is invalid",
				reason ? reason : "unknown");
			m_profileSourceContextDeferred = true;
		}
		return;
	}
	m_profileSourceContextDeferred = false;
	if (!result.changed)
		return;

	DebugLog::Log("Unified profile rule-context changed: reason=%s generation=%llu",
		reason ? reason : "unknown",
		static_cast<unsigned long long>(result.snapshot ? result.snapshot->generation : 0));
	const bool queueProfileReset = previousSnapshot && result.snapshot &&
		!result.snapshot->queue.profile.empty() &&
		previousSnapshot->queue.profile != result.snapshot->queue.profile;
	ApplyUnifiedProfileSnapshot(result.snapshot, true, queueProfileReset);
	if (queueProfileReset)
		QueueUnifiedQueueProfileReset(result.snapshot,
			"rule-context:" + std::string(reason ? reason : "unknown"));
	ScheduleUnifiedProfileActions(result.actions);
}

void CVideoProcessorDlg::PublishActiveProfileStatus()
{
	const auto snapshot = m_profileRuntime.GetSnapshot();
	if (!snapshot) return;
	std::vector<CString> rendererSections;
	const bool shaderAvailable = m_videoRenderer &&
		m_videoRenderer->GetActiveShaderSections(rendererSections);
	std::vector<std::string> shaderSections;
	shaderSections.reserve(rendererSections.size());
	for (const CString& section : rendererSections)
		shaderSections.emplace_back(CStringA(section).GetString());
	const uint64_t rendererGeneration =
		m_rendererGeneration.load(std::memory_order_acquire);
	const std::string sourceEotf = m_builtVideoState && m_builtVideoState->valid ?
		CStringA(ToString(m_builtVideoState->eotf)).GetString() : std::string();
	const std::string sourceColorSpace = m_builtVideoState && m_builtVideoState->valid ?
		CStringA(ToString(m_builtVideoState->colorspace)).GetString() : std::string();
    RendererOutputContract::Status outputStatus;
    const bool outputAvailable = m_videoRenderer && m_videoRenderer->GetOutputContractStatus(outputStatus);
	ActiveProfileStatus::Publish(GetCurrentProcessId(), snapshot->generation,
		RendererProfileConfig::FormatSelections(snapshot->effectiveSelections),
		rendererGeneration, shaderAvailable,
		shaderSections, sourceEotf, sourceColorSpace, outputAvailable ? outputStatus.uiSummary : std::string(),
        outputAvailable && outputStatus.calibrationStatusAvailable,
        outputAvailable && outputStatus.calibrationLutAttached,
        outputAvailable ? outputStatus.calibrationConfigIdentity : 0,
        outputAvailable ? outputStatus.calibrationConfigPath : std::string(), snapshot->configuration.get());
}

std::map<std::string, std::string>
CVideoProcessorDlg::GetProfileOverlaySelections(
	const UnifiedProfileRuntime::Snapshot& snapshot) const
{
	auto selections = RendererProfileConfig::FormatSelections(
		snapshot.effectiveSelections);
	ConfigFile shaderConfig;
	if (!shaderConfig.Load(ConfigFile::RENDERER_FILENAME))
		return selections;

	RendererProfileConfig::Model profileModel;
	std::string profileError;
	if (RendererProfileConfig::Read(shaderConfig, profileModel, profileError))
	{
		std::map<std::string, size_t> optionCounts;
		for (const RendererProfileConfig::Group& group : profileModel.groups)
			optionCounts[group.name] = group.profiles.size();
		// Shader groups remain visible even when their only configured profile is
		// an empty root.  The OSD derives Off from the selected profile's files;
		// it is not a reserved configuration value.
		optionCounts.erase("nls");
		optionCounts.erase("standard_shaders");
		selections = ProfileChangeOverlay::FilterSingleOptionGroups(
			selections, optionCounts);
		// The persisted identifier may be technical (for example
		// viewport_16x9). The overlay must show the configured profile label,
		// not a prettified section suffix.
		for (auto& selection : selections)
		{
			// State labels come from the committed application configuration.
			if (RendererProfileConfig::IsStateSection(selection.first))
				continue;
			if (selection.first == "nls" ||
				selection.first == "standard_shaders")
			{
				const auto typed = snapshot.effectiveSelections.find(selection.first);
				selection.second = ProfileChangeOverlay::ShaderSelectionStatus(
					profileModel, selection.first,
					typed == snapshot.effectiveSelections.end() ?
						RendererProfileConfig::Selection() : typed->second);
				continue;
			}
		}
	}
	return selections;
}

void CVideoProcessorDlg::ShowProfileOverlayItems(
	const std::vector<ProfileChangeOverlay::Item>& items,
	bool replaceExisting, const char* reason)
{
	if (items.empty())
		return;
	if (m_profileChangeDisplaySeconds == 0)
	{
		ClearProfileChangeOverlay();
		DebugLog::Log(
			"Profile overlay suppressed: reason=%s changes=%zu",
			reason ? reason : "unknown", items.size());
		return;
	}

	if (replaceExisting)
		m_profileChangeOverlayItems = items;
	else
	{
		for (const auto& item : items)
		{
			const auto existing = std::find_if(m_profileChangeOverlayItems.begin(),
				m_profileChangeOverlayItems.end(), [&item](const auto& candidate)
				{
					return candidate.group == item.group;
				});
			if (existing == m_profileChangeOverlayItems.end())
				m_profileChangeOverlayItems.push_back(item);
			else
				*existing = item;
		}
	}
	const auto rank = [](const std::string& group)
	{
		const auto& order = ProfileChangeOverlay::PreferredOrder();
		const auto position = std::find(order.begin(), order.end(), group);
		return position == order.end() ? order.size() :
			static_cast<size_t>(position - order.begin());
	};
	std::stable_sort(m_profileChangeOverlayItems.begin(),
		m_profileChangeOverlayItems.end(), [&rank](const auto& first,
			const auto& second)
		{
			const size_t firstRank = rank(first.group);
			const size_t secondRank = rank(second.group);
			return firstRank == secondRank ? first.group < second.group :
				firstRank < secondRank;
		});

	const ULONGLONG now = GetTickCount64();
	const auto timing = ProfileChangeOverlay::ResolveTiming(
		m_profileChangeDisplaySeconds);
	// Profile changes have their own settling delay, independent of shader
	// preparation. Explicitly requesting the current profiles stays immediate.
	constexpr ULONGLONG profileChangeNoticeDelayMs = 250;
	m_profileChangeOverlayShowAfter = now +
		(replaceExisting ? 0 : profileChangeNoticeDelayMs);
	m_profileChangeOverlayHoldUntil = m_profileChangeOverlayShowAfter + timing.holdMilliseconds;
	m_profileChangeOverlayFadeUntil = m_profileChangeOverlayShowAfter + timing.totalMilliseconds;
	KillTimer(PROFILE_CHANGE_OVERLAY_TIMER_ID);
	SetTimer(PROFILE_CHANGE_OVERLAY_TIMER_ID, 50, nullptr);
	UpdateProfileChangeOverlay(now);
	std::ostringstream summary;
	for (size_t index = 0; index < items.size(); ++index)
	{
		if (index != 0) summary << ", ";
		summary << items[index].label << '=' << items[index].value;
	}
	DebugLog::Log(
		"Profile overlay scheduled: reason=%s delay_ms=%llu duration_ms=%llu hold_ms=%llu fade_ms=%llu selections=%s",
		reason ? reason : "unknown", m_profileChangeOverlayShowAfter - now, timing.totalMilliseconds,
		timing.holdMilliseconds, timing.fadeMilliseconds,
		summary.str().c_str());
}

void CVideoProcessorDlg::PublishProfileChangeOverlay(
	const std::shared_ptr<const UnifiedProfileRuntime::Snapshot>& snapshot,
	bool forceSelectionResolution)
{
	if (!snapshot)
		return;
	if (!ProfileChangeOverlay::NeedsSelectionResolution(
			m_profileChangeOverlaySelectionResolutionInitialized,
			m_profileChangeOverlayEffectiveSelections,
			snapshot->effectiveSelections,
			forceSelectionResolution))
	{
		return;
	}
	m_profileChangeOverlayEffectiveSelections = snapshot->effectiveSelections;
	m_profileChangeOverlaySelectionResolutionInitialized = true;
	const auto currentSelections = GetProfileOverlaySelections(*snapshot);
	if (!m_profileChangeOverlayInitialized)
	{
		m_profileChangeOverlaySelections = currentSelections;
		m_profileChangeOverlayInitialized = true;
		return;
	}
	// Startup builds the effective selection map in stages before a renderer
	// exists. Keep that evolving state as the baseline instead of presenting
	// normal initialization as a user-visible profile change.
	if (!m_videoRenderer)
	{
		m_profileChangeOverlaySelections = currentSelections;
		return;
	}

	std::string screenName;
	snapshot->LookupVariable("screen_config", screenName);
	const std::vector<ProfileChangeOverlay::Item> changed =
		ProfileChangeOverlay::CollectChanges(m_profileChangeOverlaySelections,
			currentSelections, screenName, snapshot->configuration.get());
	m_profileChangeOverlaySelections = currentSelections;
	if (changed.empty())
		return;
	ShowProfileOverlayItems(changed, false, "selection-change");
}

void CVideoProcessorDlg::UpdateProfileChangeOverlay(ULONGLONG now)
{
	if (m_profileShaderStatus.IsEmpty() && (m_profileChangeOverlayItems.empty() ||
		now >= m_profileChangeOverlayFadeUntil))
	{
		ClearProfileChangeOverlay();
		return;
	}
	if (!m_videoRenderer || !m_statsOverlay ||
		!m_videoRenderer->SupportsNativeStatsOverlay())
		return;

	uint8_t opacity = 255;
	if (m_profileShaderStatus.IsEmpty() && now > m_profileChangeOverlayHoldUntil)
	{
		const ULONGLONG fadeDuration = m_profileChangeOverlayFadeUntil -
			m_profileChangeOverlayHoldUntil;
		const ULONGLONG remaining = m_profileChangeOverlayFadeUntil - now;
		opacity = fadeDuration == 0 ? 0 : static_cast<uint8_t>(
			(static_cast<unsigned long long>(remaining) * 255) / fadeDuration);
	}
	std::vector<uint8_t> pixels;
	int width = 0;
	int height = 0;
	int stride = 0;
	// Hide pending profile rows, but let the independently timed shader status
	// render normally in the shared banner.
	const std::vector<ProfileChangeOverlay::Item> noProfiles;
	const auto& visibleProfiles = now < m_profileChangeOverlayShowAfter ?
		noProfiles : m_profileChangeOverlayItems;
    const auto items = ProfileChangeOverlay::WithShaderStatus(visibleProfiles,
        m_profileShaderStatus == TEXT("Preparing shaders..."), !m_profileShaderStatus.IsEmpty() &&
        m_profileShaderStatus != TEXT("Preparing shaders..."));
	if (items.empty())
	{
		m_videoRenderer->SetNativeProfileOverlay(nullptr, 0, 0, 0, 0);
		return;
	}
	if (m_statsOverlay->RenderProfileChangesBgra(
		items, opacity, pixels, width, height, stride, now))
	{
		m_videoRenderer->SetNativeProfileOverlay(
			pixels.data(), pixels.size(), width, height, stride);
	}
}

void CVideoProcessorDlg::ClearProfileChangeOverlay()
{
	KillTimer(PROFILE_CHANGE_OVERLAY_TIMER_ID);
	if (m_videoRenderer)
		m_videoRenderer->SetNativeProfileOverlay(nullptr, 0, 0, 0, 0);
	m_profileChangeOverlayItems.clear();
    m_profileShaderStatus.Empty();
	m_profileChangeOverlayShowAfter = 0;
	m_profileChangeOverlayHoldUntil = 0;
	m_profileChangeOverlayFadeUntil = 0;
}

void CVideoProcessorDlg::ApplyUnifiedProfileSnapshot(
	const std::shared_ptr<const UnifiedProfileRuntime::Snapshot>& snapshot,
	bool allowRestart, bool queueProfileResetPending)
{
	if (!snapshot)
		return;
	PublishActiveProfileStatus();
	PublishProfileChangeOverlay(snapshot);

    if (m_fullscreenFlipRecovery.Preferred() != snapshot->preferIndependentFlip)
    {
        m_fullscreenFlipRecovery.SetPreferred(snapshot->preferIndependentFlip);
        if (m_fullScreenVideoWindow)
            m_fullScreenVideoWindow->SetShellFullscreen(snapshot->preferIndependentFlip,
                m_activeRendererIsDirectShow, m_windowedFullScreenMode);
        DebugLog::Log("VP fullscreen preference: prefer_independent=%d", int(snapshot->preferIndependentFlip));
    }

    if (!snapshot->outputDisplayMonitor.empty())
    {
        const CString requested(snapshot->outputDisplayMonitor.c_str());
        if (requested.CompareNoCase(m_fullscreenMonitorName) != 0)
        {
            FullscreenMonitorName(requested);
            DisplayWindowGeometry::PhysicalCoordinates physicalCoordinates(
                m_fullScreenVideoWindow && m_fullScreenVideoWindow->UsesPhysicalCoordinates());
            // Use the existing fullscreen window and normal resize coordination.
            // Config live apply must preserve keyboard focus.
            const auto monitors = DisplayMonitorInventory::Enumerate();
            const auto* selected = DisplayMonitorInventory::Resolve(monitors, requested.GetString());
            if (selected && m_fullScreenVideoWindow && !m_fullscreenRetargetPending)
            {
                MONITORINFO info{sizeof(info)};
                const HWND window = m_fullScreenVideoWindow->GetHWND();
                if (::IsWindow(window) && GetMonitorInfoW(selected->handle, &info))
                    ::SetWindowPos(window, nullptr, info.rcMonitor.left, info.rcMonitor.top,
                        info.rcMonitor.right - info.rcMonitor.left, info.rcMonitor.bottom - info.rcMonitor.top,
                        SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER);
            }
        }
    }

	// Capture validated shader intent before any renderer-transition or missing-
	// renderer early return below. Config apply can publish the new profile
	// snapshot before the replacement renderer is constructed; the fresh
	// renderer must replay this exact selection rather than start in Off.
	if (snapshot->managesShaderProfiles || m_hasRequestedShaderProfiles)
	{
		std::vector<std::string> shaderProfiles;
		auto appendShaderProfiles = [&snapshot, &shaderProfiles](
			const char* group, const char* sectionName)
		{
			const auto selected = snapshot->effectiveSelections.find(group);
			if (selected == snapshot->effectiveSelections.end()) return;
			for (const std::string& name : selected->second)
				shaderProfiles.push_back(ActiveProfileStatus::SectionFor(sectionName, name, snapshot->configuration.get()));
		};
		appendShaderProfiles("nls", "nls");
		appendShaderProfiles("standard_shaders", "standard");
		m_requestedShaderProfiles = std::move(shaderProfiles);
		m_hasRequestedShaderProfiles = true;
		m_requestedShaderSelector.Empty();
		DebugLog::Log("Unified shader profile intent retained: count=%llu",
			static_cast<unsigned long long>(m_requestedShaderProfiles.size()));
	}

	// A paired renderer/profile shortcut can commit a new queue while the old
	// renderer is being retired. In particular, a DirectShow graph owns madVR's
	// filter callbacks until its asynchronous teardown completes. Do not mutate
	// that old graph with settings meant for the selected replacement renderer.
	// The committed snapshot is retained by m_profileRuntime and is applied when
	// the fresh renderer is constructed below the lifecycle boundary.
	CString selectedRendererName;
	const int selectedRenderer = m_rendererCombo.GetCurSel();
	bool selectedRendererIsDirectShow = false;
	RendererQueueLaunchDesired selectedQueueDesired;
	bool selectedQueueDesiredKnown = false;
	if (selectedRenderer >= 0)
	{
		m_rendererCombo.GetLBText(selectedRenderer, selectedRendererName);
		const RendererId* renderer = reinterpret_cast<const RendererId*>(
			m_rendererCombo.GetItemData(selectedRenderer));
		selectedRendererIsDirectShow = renderer &&
			renderer->backend == RendererBackend::DIRECTSHOW;
	}
	// Publish the selected backend's construction input before the transition
	// early-return below.  The retiring renderer must not be mutated, but the
	// successor must still see the newest committed profile rather than the
	// previous backend's visible edit value.
	if (selectedRendererIsDirectShow && !snapshot->queue.profile.empty())
	{
		m_directShowQueueCapacity = std::max<size_t>(1,
			snapshot->queue.hasQueueSize ? snapshot->queue.queueSize :
			m_profileBaseQueueCapacity);
		selectedQueueDesired = PublishRendererQueueLaunchDesired(
			RendererQueueLaunchBackend::DirectShow,
			m_directShowQueueCapacity, snapshot->generation,
			"unified-profile");
		selectedQueueDesiredKnown = true;
		DebugLog::Log(
			"DirectShow queue launch intent retained: profile=%s "
			"profile_generation=%llu capacity=%zu active_generation=%u",
			snapshot->queue.profile.c_str(),
			static_cast<unsigned long long>(snapshot->generation),
			m_directShowQueueCapacity,
			m_rendererGeneration.load(std::memory_order_acquire));
	}
	const bool selectedRendererDiffers = m_videoRenderer &&
		!selectedRendererName.IsEmpty() &&
		!m_activeRendererName.IsEmpty() &&
		selectedRendererName.CompareNoCase(m_activeRendererName) != 0;
	if (m_rendererState == RendererState::RENDERSTATE_STOPPING ||
		selectedRendererDiffers)
	{
		DebugLog::Log(
			"Unified profile application deferred: renderer_state=%d active=%S selected=%S queue=%s reason=renderer-transition",
			static_cast<int>(m_rendererState),
			m_activeRendererName.IsEmpty() ? L"(none)" :
				m_activeRendererName.GetString(),
			selectedRendererName.IsEmpty() ? L"(none)" :
				selectedRendererName.GetString(),
			snapshot->queue.profile.empty() ? "(none)" :
				snapshot->queue.profile.c_str());
		return;
	}

	bool lldvPolicyChanged = false;
	const int desiredDvMode = snapshot->lldv.hasDolbyVisionTunnel
		? (snapshot->lldv.dolbyVisionTunnel ? 1 : 0) : -1;
	if (m_profileDolbyVisionTunnelOverride != desiredDvMode)
	{
		m_profileDolbyVisionTunnelOverride = desiredDvMode;
		lldvPolicyChanged = true;
		DebugLog::Log("DV profile mode applied: profile=%s mode=%s",
			snapshot->lldv.profile.empty() ? "(none)" : snapshot->lldv.profile.c_str(),
			snapshot->lldv.UseDolbyVisionTunnel(m_enableDolbyVisionTunnel)
				? "DV Tunneling" : "LLDV");
	}
	if (!snapshot->lldv.profile.empty())
	{
		auto applyLldvOverride = [&lldvPolicyChanged](double& destination,
			bool configured, double value)
		{
			const double desired = configured ? value : -1.0;
			if (destination != desired)
			{
				destination = desired;
				lldvPolicyChanged = true;
			}
		};
		applyLldvOverride(m_profileLldvMaxCllOverride,
			snapshot->lldv.hasMaxCll, snapshot->lldv.maxCll);
		applyLldvOverride(m_profileLldvMaxFallOverride,
			snapshot->lldv.hasMaxFall, snapshot->lldv.maxFall);
		applyLldvOverride(m_profileLldvMasteringMinLuminanceOverride,
			snapshot->lldv.hasMasteringMinLuminance,
			snapshot->lldv.masteringMinLuminance);
		applyLldvOverride(m_profileLldvMasteringMaxLuminanceOverride,
			snapshot->lldv.hasMasteringMaxLuminance,
			snapshot->lldv.masteringMaxLuminance);
		if (lldvPolicyChanged)
			DebugLog::Log(
				"LLDV profile applied: profile=%s max_cll=%g max_fall=%g mastering_min=%g mastering_max=%g",
				snapshot->lldv.profile.c_str(),
				m_profileLldvMaxCllOverride,
				m_profileLldvMaxFallOverride,
				m_profileLldvMasteringMinLuminanceOverride,
				m_profileLldvMasteringMaxLuminanceOverride);
	}

	if (!m_videoRenderer)
	{
		// With no signal there may be no successor to recheck a changed
		// profile. Let UpdateState restore after the retirement worker exits.
		if (allowRestart && m_refreshHandoff && m_refreshHandoffReason == RefreshHandoffReason::FixedResync &&
			(!m_captureDeviceVideoState || !m_captureDeviceVideoState->valid))
		{
			m_refreshCaptureEpoch = 0;
			PostMessage(WM_MESSAGE_RENDERER_INTENT_READY, 0, 0);
		}
		return;
	}
	bool shaderRestartRequired = false;
	CString activeRule;
	if (m_hasRequestedShaderProfiles &&
		m_videoRenderer->SelectShaderProfiles(
		m_requestedShaderProfiles, activeRule, shaderRestartRequired))
	{
		DebugLog::Log("Unified shader profiles applied: count=%llu active=%s",
			static_cast<unsigned long long>(m_requestedShaderProfiles.size()),
			CStringA(activeRule).GetString());
	}
	else if (m_hasRequestedShaderProfiles)
	{
		DebugLog::Log(
			"Unified shader profiles are not yet applicable; retained for renderer construction");
	}
	if (m_activeRendererIsDirectShow && selectedQueueDesiredKnown)
	{
		if (const auto directShowRenderer =
			std::dynamic_pointer_cast<DirectShowVideoRenderer>(m_videoRenderer))
		{
			directShowRenderer->SetFrameQueueConstructionContract(
				selectedQueueDesired.key.capacity,
				selectedQueueDesired.effectiveRevision,
				selectedQueueDesired.profileGeneration);
		}
	}
	if (lldvPolicyChanged && allowRestart && m_captureDeviceVideoState &&
		m_rendererState != RendererState::RENDERSTATE_STOPPING)
	{
		// A manual profile selection can arrive while BuildPushVideoState is
		// refreshing automatic profiles. Defer the next state build instead of
		// re-entering that path, so the selected metadata is pushed even when no
		// new capture notification follows the shortcut.
		m_lldvProfileApplyPending = true;
		SetTimer(LLDV_PROFILE_APPLY_TIMER_ID, 1, nullptr);
	}

	bool queuePolicyChanged = false;
	bool queueCapacityChanged = false;
	if (!snapshot->queue.profile.empty())
	{
		if (!m_profileQueueDefaultsCaptured)
		{
			m_profileBaseLeadFrames =
				videoProcessorApp.GetPresentationLeadFrames();
			m_profileBaseTargetFrames =
				videoProcessorApp.GetQueueSteadyReserveFrames();
			m_profileBaseActivePictureLookaheadFrames =
				videoProcessorApp.GetActivePictureLookaheadFrames();
			m_profileBaseStartupPrerollFrames =
				videoProcessorApp.GetQueueStartupPrerollFrames();
			m_profileBaseQueueResetDelaySeconds = m_queueResetDelaySeconds;
			m_profileBaseQueueResetHighWaterPercent =
				m_queueResetHighWaterPercent;
			m_profileQueueDefaultsCaptured = true;
		}
		const size_t desiredQueueSize = snapshot->queue.hasQueueSize ?
			snapshot->queue.queueSize : m_profileBaseQueueCapacity;
		if (GetRendererVideoFrameQueueSizeMax() != desiredQueueSize)
		{
			CString queueSize;
			queueSize.Format(TEXT("%zu"), desiredQueueSize);
			m_defaultQueueSize = queueSize;
			m_rendererVideoFrameQueueSizeMaxEdit.SetWindowText(queueSize);
			// DirectShow received the coherent desired tuple above, including
			// same-capacity profile-generation evidence.
			if (!m_activeRendererIsDirectShow)
				m_videoRenderer->SetFrameQueueMaxSize(desiredQueueSize);
			queueCapacityChanged = true;
			queuePolicyChanged = true;
		}
		const size_t desiredLeadFrames = snapshot->queue.hasLeadFrames ?
			snapshot->queue.leadFrames : m_profileBaseLeadFrames;
		if (videoProcessorApp.GetPresentationLeadFrames() != desiredLeadFrames)
		{
			videoProcessorApp.SetPresentationLeadFrames(desiredLeadFrames);
			m_videoRenderer->SetPresentationLeadFrames(desiredLeadFrames, true);
			queuePolicyChanged = true;
		}
		const size_t desiredTargetFrames = snapshot->queue.hasTargetFrames ?
			snapshot->queue.targetFrames : m_profileBaseTargetFrames;
		const size_t desiredStartupPreroll =
			snapshot->queue.hasStartupPrerollFrames ?
			snapshot->queue.startupPrerollFrames :
			m_profileBaseStartupPrerollFrames;
		if (videoProcessorApp.GetQueueSteadyReserveFrames() != desiredTargetFrames ||
			videoProcessorApp.GetQueueStartupPrerollFrames() != desiredStartupPreroll)
		{
			videoProcessorApp.SetQueueSteadyReserveFrames(desiredTargetFrames);
			videoProcessorApp.SetQueueStartupPrerollFrames(desiredStartupPreroll);
			m_videoRenderer->SetQueueFramePolicy(
				desiredStartupPreroll, desiredTargetFrames, true);
			queuePolicyChanged = true;
		}
		const size_t desiredLookahead =
			snapshot->queue.hasActivePictureLookaheadFrames ?
			snapshot->queue.activePictureLookaheadFrames :
			m_profileBaseActivePictureLookaheadFrames;
		if (videoProcessorApp.GetActivePictureLookaheadFrames() != desiredLookahead)
		{
			videoProcessorApp.SetActivePictureLookaheadFrames(desiredLookahead);
			m_videoRenderer->SetActivePictureLookaheadFrames(desiredLookahead);
			queuePolicyChanged = true;
		}
		const int desiredResetDelay =
			snapshot->queue.hasResetAfterRendererRestartSeconds ?
			snapshot->queue.resetAfterRendererRestartSeconds :
			m_profileBaseQueueResetDelaySeconds;
		const int desiredHighWater = snapshot->queue.hasResetQueueTooLargePercent ?
			snapshot->queue.resetQueueTooLargePercent :
			m_profileBaseQueueResetHighWaterPercent;
		if (m_queueResetDelaySeconds != desiredResetDelay ||
			m_queueResetHighWaterPercent != desiredHighWater)
		{
			m_queueResetDelaySeconds = desiredResetDelay;
			m_queueResetHighWaterPercent = desiredHighWater;
			queuePolicyChanged = true;
		}
		if (queuePolicyChanged)
			DebugLog::Log(
				"Queue profile applied: profile=%s capacity=%zu lead=%zu "
				"startup=%zu target=%zu lookahead=%zu reset=%ds high_water=%d%%",
				snapshot->queue.profile.c_str(),
				GetRendererVideoFrameQueueSizeMax(),
				videoProcessorApp.GetPresentationLeadFrames(),
				videoProcessorApp.GetQueueStartupPrerollFrames(),
				videoProcessorApp.GetQueueSteadyReserveFrames(),
				videoProcessorApp.GetActivePictureLookaheadFrames(),
				m_queueResetDelaySeconds, m_queueResetHighWaterPercent);
	}

	CString activeState;
	bool rendererRestartRequired = false;
	bool liveResetRequired = false;
	if (!m_videoRenderer->ApplyApplicationState(
		*snapshot, activeState, rendererRestartRequired, liveResetRequired))
		return;
	rendererRestartRequired = rendererRestartRequired || shaderRestartRequired;

	DebugLog::Log("Applied unified profile state: %s",
		CStringA(activeState).GetString());
	// A source queue reset cannot resize VP's swap chain. Let fresh
	// construction satisfy the pending profile reset for this generation.
	if (allowRestart && rendererRestartRequired &&
		(!queueProfileResetPending || !m_activeRendererIsDirectShow))
	{
		if (m_rendererFullscreenCheck.GetCheck() && m_fullScreenVideoWindow &&
			IsWindow(m_fullScreenVideoWindow->GetHWND()))
		{
			m_preserveFullscreenHostForProfileRestart = true;
			DebugLog::Log(
				"Unified profile restart: preserving fullscreen host hwnd=%p",
				m_fullScreenVideoWindow->GetHWND());
		}
		DebugLog::Log(
			"Unified profile changed a renderer construction setting; restarting renderer");
		m_postRendererStartRequiresGraph = false;
		m_wantToRestartRenderer = true;
		UpdateState();
	}
	else if (allowRestart && queueCapacityChanged &&
		m_activeRendererIsDirectShow)
	{
		EvaluateDirectShowQueueLaunchContract("profile-capacity-change");
		if (m_wantToRestartRenderer)
			UpdateState();
		else if (!m_queueLaunchContractTerminalFailure)
			DebugLog::Log(
				"DirectShow queue capacity recreation deferred: generation=%u "
				"reason=construction-or-reset-not-stable",
				m_rendererGeneration.load(std::memory_order_acquire));
	}
	else if (allowRestart && liveResetRequired && !queueProfileResetPending)
	{
		DebugLog::Log(
			"Rendering profile applied live; requesting cache-preserving queue reset");
		RequestRendererReset(RendererResetReason::ProfileChange, false, 0);
	}
	else if (allowRestart && queuePolicyChanged && !queueProfileResetPending)
	{
		const UINT delayMs = static_cast<UINT>(
			(std::max)(0, m_queueResetDelaySeconds)) * 1000;
		DebugLog::Log(
			"Queue policy apply reset selected: backend=%s "
			"origin=automatic-profile scope=graph delay=%u",
			m_activeRendererIsDirectShow ? "DirectShow/madVR" : "VP Renderer",
			delayMs);
		RequestRendererReset(RendererResetReason::Manual, true, delayMs,
			RendererResetOrigin::AutomaticProfile,
			snapshot ? snapshot->generation : 0);
	}
}


void CVideoProcessorDlg::QueueUnifiedQueueProfileReset(
	const std::shared_ptr<const UnifiedProfileRuntime::Snapshot>& snapshot,
	const std::string& source)
{
	if (!snapshot)
		return;
	const QueueProfileRestartPolicy::EnqueueResult result =
		QueueProfileRestartPolicy::Enqueue(m_queueProfileResetRequest,
			snapshot->generation, snapshot->queue.profile, source);
	if (result == QueueProfileRestartPolicy::EnqueueResult::Ignored)
		return;
	DebugLog::Log(
		"Queue profile reset: profile=%s source=%s generation=%llu outcome=%s "
		"action=awaiting-selection-settle",
		snapshot->queue.profile.c_str(), source.c_str(),
		static_cast<unsigned long long>(snapshot->generation),
		result == QueueProfileRestartPolicy::EnqueueResult::Coalesced ?
			"coalesced" : "queued");
	KillTimer(QUEUE_PROFILE_RESET_TIMER_ID);
	SetTimer(QUEUE_PROFILE_RESET_TIMER_ID,
		QUEUE_PROFILE_RESET_DEBOUNCE_MS, nullptr);
}


bool CVideoProcessorDlg::TryConsumeQueueProfileResetSatisfiedByFreshConstruction()
{
	if (!m_queueProfileResetRequest.pending ||
		!m_freshRendererProfileConstruction)
	{
		return false;
	}

	QueueProfileRestartPolicy::FreshConstructionEvidence satisfaction;
	const uint32_t currentRendererGeneration =
		m_rendererGeneration.load(std::memory_order_acquire);
	satisfaction.freshConstruction =
		currentRendererGeneration ==
			m_freshRendererProfileRendererGeneration;
	satisfaction.running = m_videoRenderer &&
		m_rendererState == RendererState::RENDERSTATE_RENDERING;
	satisfaction.directShow = m_activeRendererIsDirectShow;
	satisfaction.rendererGeneration = currentRendererGeneration;
	satisfaction.appliedSnapshotGeneration =
		m_freshRendererProfileSnapshotGeneration;
	satisfaction.appliedProfile = m_freshRendererProfileName;
	const auto currentSnapshot = m_profileRuntime.GetSnapshot();
	if (currentSnapshot)
	{
		satisfaction.currentSnapshotGeneration = currentSnapshot->generation;
		satisfaction.currentProfile = currentSnapshot->queue.profile;
	}

	if (satisfaction.directShow)
	{
		const auto renderer =
			std::dynamic_pointer_cast<DirectShowVideoRenderer>(m_videoRenderer);
		if (renderer)
		{
			const auto audit =
				renderer->GetFrameQueueConstructionContractSnapshot();
			RendererQueueLaunchDesired desired;
			satisfaction.directShowAuditComplete = audit.desiredKnown &&
				audit.committed && audit.currentCapacityKnown &&
				audit.allocatorRecorded && audit.launchRecorded &&
				audit.activationRecorded &&
				m_queueLaunchContractModel.LatestDesired(desired) &&
				desired.key.backend == RendererQueueLaunchBackend::DirectShow;
			const bool estimateSatisfied = !audit.downstreamEstimateKnown ||
				audit.estimateSatisfaction ==
					DirectShowQueueConstructionContract::
						EstimateSatisfaction::Satisfied;
			satisfaction.directShowAuditConsistent =
				satisfaction.directShowAuditComplete &&
				!audit.recreationRequired && estimateSatisfied &&
				audit.key.rendererGeneration == currentRendererGeneration &&
				desired.key.capacity == audit.constructedCapacity &&
				desired.key.capacity == audit.currentCapacity &&
				desired.effectiveRevision == audit.key.contractRevision &&
				desired.profileGeneration ==
					m_freshRendererProfileSnapshotGeneration &&
				desired.profileGeneration ==
					audit.constructedProfileGeneration &&
				audit.constructedProfileGeneration ==
					m_freshRendererProfileSnapshotGeneration;
		}
	}

	QueueProfileRestartPolicy::PendingRequest satisfiedRequest;
	const bool consumed = QueueProfileRestartPolicy::
		ConsumeIfSatisfiedByFreshConstruction(
			m_queueProfileResetRequest, satisfaction, satisfiedRequest);
	m_freshRendererProfileConstruction = false;
	if (!consumed)
		return false;

	KillTimer(QUEUE_PROFILE_RESET_TIMER_ID);
	DebugLog::Log(
		"Queue profile reset: profile=%s source=%s generation=%llu "
		"origin=automatic-profile outcome=consumed "
		"action=fresh-construction-satisfied renderer_generation=%u "
		"applied_generation=%llu backend=%s audit_complete=%d "
		"audit_consistent=%d",
		satisfiedRequest.profile.c_str(), satisfiedRequest.source.c_str(),
		static_cast<unsigned long long>(
			satisfiedRequest.snapshotGeneration),
		satisfaction.rendererGeneration,
		static_cast<unsigned long long>(
			satisfaction.appliedSnapshotGeneration),
		satisfaction.directShow ? "DirectShow/madVR" : "VP Renderer",
		satisfaction.directShowAuditComplete ? 1 : 0,
		satisfaction.directShowAuditConsistent ? 1 : 0);
	return true;
}


void CVideoProcessorDlg::DispatchQueuedQueueProfileReset()
{
	QueueProfileRestartPolicy::PendingRequest request;
	if (!QueueProfileRestartPolicy::Consume(m_queueProfileResetRequest,
		request))
		return;
	const std::string& profile = request.profile;
	if (!m_videoRenderer)
	{
		QueueProfileRestartPolicy::Enqueue(m_queueProfileResetRequest,
			request.snapshotGeneration, profile, request.source);
		DebugLog::Log(
			"Queue profile reset: profile=%s source=%s generation=%llu "
			"outcome=deferred action=await-renderer-ready",
			profile.c_str(), request.source.c_str(),
			static_cast<unsigned long long>(request.snapshotGeneration));
		return;
	}
	if (m_rendererState == RendererState::RENDERSTATE_FAILED)
	{
		DebugLog::Log(
			"Queue profile reset: profile=%s source=%s generation=%llu "
			"outcome=failed action=resolve-renderer-error-then-use-Restart-Renderer",
			profile.c_str(), request.source.c_str(),
			static_cast<unsigned long long>(request.snapshotGeneration));
		m_rendererStateText.SetWindowText(TEXT("Queue profile reset unavailable"));
		m_windowedVideoWindow.SetWindowText(
			TEXT("Queue profile applied. Resolve the renderer error, then use Reset queues."));
		return;
	}
	if (m_rendererState != RendererState::RENDERSTATE_RENDERING ||
		m_wantToRestartRenderer)
	{
		QueueProfileRestartPolicy::Enqueue(m_queueProfileResetRequest,
			request.snapshotGeneration, profile, request.source);
		DebugLog::Log(
			"Queue profile reset: profile=%s source=%s generation=%llu "
			"outcome=deferred action=await-renderer-ready state=%d restart_pending=%d",
			profile.c_str(), request.source.c_str(),
			static_cast<unsigned long long>(request.snapshotGeneration),
			static_cast<int>(m_rendererState), m_wantToRestartRenderer ? 1 : 0);
		return;
	}

	const UINT delayMs = static_cast<UINT>(
		(std::max)(0, m_queueResetDelaySeconds)) * 1000;
	DebugLog::Log(
		"Queue profile reset: profile=%s source=%s generation=%llu backend=%s "
		"origin=automatic-profile action=automatic-profile-reset delay=%u",
		profile.c_str(), request.source.c_str(),
		static_cast<unsigned long long>(request.snapshotGeneration),
		m_activeRendererIsDirectShow ? "DirectShow/madVR" : "VP Renderer",
		delayMs);
	// Preserve the established operator-strength priority without misreporting
	// this timer-driven profile reset as a user command.
	const RendererResetCoordinator::SubmissionReceipt receipt =
		RequestRendererReset(RendererResetReason::Manual, true, delayMs,
			RendererResetOrigin::AutomaticProfile,
			request.snapshotGeneration);
	const bool profileResetCovered = receipt.accepted &&
		RendererResetHasOrigin(receipt.selectedOriginContributors,
			RendererResetOrigin::AutomaticProfile);
	if (!profileResetCovered)
	{
		const bool restored = QueueProfileRestartPolicy::
			RestoreConsumedIfEmpty(m_queueProfileResetRequest, request);
		DebugLog::Log(
			"Queue profile reset: profile=%s source=%s generation=%llu "
			"origin=automatic-profile outcome=deferred action=retry-submission "
			"restored=%d request=%llu disposition=%s selected_request=%llu "
			"contributors=0x%x",
			profile.c_str(), request.source.c_str(),
			static_cast<unsigned long long>(request.snapshotGeneration),
			restored ? 1 : 0,
			static_cast<unsigned long long>(receipt.requestSequence),
			ResetSubmissionDispositionName(receipt.disposition),
			static_cast<unsigned long long>(receipt.selectedSequence),
			static_cast<unsigned int>(
				receipt.selectedOriginContributors));
		KillTimer(QUEUE_PROFILE_RESET_TIMER_ID);
		SetTimer(QUEUE_PROFILE_RESET_TIMER_ID,
			QUEUE_PROFILE_RESET_DEBOUNCE_MS, nullptr);
	}
}


void CVideoProcessorDlg::OnCommandReapplyRules()
{
	if (!m_profileRuntime.IsInitialized())
	{
		DebugLog::Log("Re-apply rules ignored: unified profile runtime is unavailable");
		return;
	}

	const auto previousSnapshot = m_profileRuntime.GetSnapshot();
	UnifiedProfileRuntime::RefreshResult result;
	std::vector<std::string> clearedGroups;
	std::string error;
	const bool sourceContextAvailable = m_builtVideoState && m_builtVideoState->valid;
	if (!m_profileRuntime.ReapplyRules(GetUnifiedProfileSourceLookup(),
		sourceContextAvailable, result, clearedGroups, error))
	{
		DebugLog::Log("Re-apply rules failed: %s", error.c_str());
		return;
	}
	if (result.deferred)
	{
		DebugLog::Log(
			"Re-apply rules deferred: capture state is invalid; retained committed profiles");
		return;
	}
	m_profileSourceContextDeferred = false;

	std::ostringstream cleared;
	for (size_t index = 0; index < clearedGroups.size(); ++index)
	{
		if (index != 0)
			cleared << ',';
		cleared << clearedGroups[index];
	}
	const bool queueProfileReset = previousSnapshot && result.snapshot &&
		!result.snapshot->queue.profile.empty() &&
		previousSnapshot->queue.profile != result.snapshot->queue.profile;
	DebugLog::Log(
		"Profile rules re-applied: cleared_overrides=%s changed=%d queue=%s->%s",
		clearedGroups.empty() ? "none" : cleared.str().c_str(),
		result.changed ? 1 : 0,
		previousSnapshot ? previousSnapshot->queue.profile.c_str() : "none",
		result.snapshot ? result.snapshot->queue.profile.c_str() : "none");
	if (!result.changed)
		return;

	ApplyUnifiedProfileSnapshot(result.snapshot, true, queueProfileReset);
	if (queueProfileReset)
		QueueUnifiedQueueProfileReset(result.snapshot, "reapply-rules");
	ScheduleUnifiedProfileActions(result.actions);
}


void CVideoProcessorDlg::OnCommandShowProfiles()
{
	const auto snapshot = m_profileRuntime.GetSnapshot();
	if (!snapshot)
	{
		DebugLog::Log(
			"Show profiles ignored: unified profile runtime is unavailable");
		return;
	}

	std::string screenName;
	snapshot->LookupVariable("screen_config", screenName);
	const auto selections = GetProfileOverlaySelections(*snapshot);
	m_profileChangeOverlaySelections = selections;
	m_profileChangeOverlayInitialized = true;
	ShowProfileOverlayItems(ProfileChangeOverlay::CollectAll(
		selections, screenName, snapshot->configuration.get()), true, "show-profiles-shortcut");
}


void CVideoProcessorDlg::ApplyUnifiedProfileSelection(
	const UnifiedProfileRuntime::SelectionResult& result, const std::string& source,
	ProfileSelectionOrigin origin)
{
	if (!result.changed || !result.snapshot)
		return;
	const bool queueWasSelected = std::any_of(result.selections.begin(),
		result.selections.end(), [](const RendererProfileConfig::KeySelection& selection)
		{ return selection.group == "queue"; });
	const bool queueReset = QueueProfileRestartPolicy::RequiresResetAfterManualSelection(
		queueWasSelected, result.snapshot->queue.profile, true);
	if (result.rendererChanged)
		ApplyUnifiedProfileSnapshot(result.snapshot, true, queueReset);
	else
	{
		PublishActiveProfileStatus();
		PublishProfileChangeOverlay(result.snapshot);
	}
	if (queueReset)
		QueueUnifiedQueueProfileReset(result.snapshot, source);
	if (origin == ProfileSelectionOrigin::Manual &&
		EventActionLauncher::IsRenderingSelectionFeedback(
			m_profileActionProcessActive.load(), result.selections, false))
		DebugLog::Log("event action rendering feedback ignored: selection=display actions=%zu",
			result.actions.size());
	else
		ScheduleUnifiedProfileActions(result.actions);
}


void CVideoProcessorDlg::ArmProfileActivationTimer()
{
	uint64_t earliest = 0;
	if (!m_wantToTerminate)
		for (const auto& pending : m_pendingProfileActivations)
			if (!earliest || pending.second.dueAt < earliest)
				earliest = pending.second.dueAt;
	if (earliest == m_profileActivationTimerDueAt)
		return;
	KillTimer(PROFILE_ACTIVATION_TIMER_ID);
	m_profileActivationTimerDueAt = 0;
	if (!earliest)
		return;
	const uint64_t now = GetTickCount64();
	if (SetTimer(PROFILE_ACTIVATION_TIMER_ID,
		earliest > now ? static_cast<UINT>(earliest - now) : 1, nullptr))
		m_profileActivationTimerDueAt = earliest;
	else
		DebugLog::Log("profile activation timer could not be armed");
}


void CVideoProcessorDlg::DispatchPendingProfileActivations()
{
	const uint64_t now = GetTickCount64();
	for (auto pending = m_pendingProfileActivations.begin();
		pending != m_pendingProfileActivations.end() && !m_wantToTerminate;)
	{
		if (pending->second.dueAt > now)
		{
			++pending;
			continue;
		}
		const std::string identity = pending->first;
		PendingProfileActivation activation = std::move(pending->second);
		m_pendingProfileActivations.erase(pending);
		const auto& invocation = activation.invocation;
		if (m_unifiedActionCoalescer.Claim(identity, activation.token) &&
			IsUnifiedActionRendererSelected(invocation.action))
		{
			UnifiedProfileRuntime::SelectionResult result;
			std::string error;
			if (m_profileRuntime.ActivateProfiles(invocation, {}, result, error))
				ApplyUnifiedProfileSelection(result, "action:" + invocation.action.name,
					ProfileSelectionOrigin::Action);
			else
				DebugLog::Log("profile activation failed: action='%s' detail=%s",
					invocation.action.name.c_str(), error.c_str());
		}
		// A committed action may enqueue another activation with this identity.
		// Let the next timer dispatch it outside the current transaction.
		break;
	}
	ArmProfileActivationTimer();
}


void CVideoProcessorDlg::ScheduleUnifiedProfileActions(
	const std::vector<UnifiedProfileRuntime::ActionInvocation>& actions)
{
	const int selection = m_rendererCombo.GetCurSel();
	ScheduleUnifiedProfileActionsForRenderer(actions,
		selection >= 0 ? selection + 1 : 0, IsAlphaRendererSelected());
}


void CVideoProcessorDlg::ScheduleUnifiedProfileActionsForRenderer(
	const std::vector<UnifiedProfileRuntime::ActionInvocation>& actions,
	int rendererSelectorIndex, bool alphaRenderer)
{
	if (!m_unifiedActionCancelEvent || actions.empty())
		return;
	const bool processActive = m_profileActionProcessActive.load();
	const std::string configPath = m_profileRuntime.ConfigPath();
	const bool hasProfileTransition = std::any_of(actions.begin(), actions.end(),
		[](const UnifiedProfileRuntime::ActionInvocation& invocation)
		{
			return invocation.action.profileActivations.empty() &&
				IsProfileTransitionEvent(invocation.event);
		});
	if (processActive && hasProfileTransition)
		DebugLog::Log("event action profile intent retained while script runs: count=%zu latest-batch-wins=1", actions.size());

	// A profile selection is a transaction. Rapid cycling must replace the
	// entire pending profile-action batch, not merely actions with the same
	// coalesce role, so only the final settled profile state is allowed to run.
	const uint64_t profileDebounceGeneration = hasProfileTransition ?
		m_profileActionDebounceGeneration.fetch_add(1) + 1 : 0;
	std::map<std::string, const UnifiedProfileRuntime::ActionInvocation*> latest;
	for (const UnifiedProfileRuntime::ActionInvocation& invocation : actions)
	{
		if (!IsUnifiedActionRendererSelectedFor(invocation.action,
			rendererSelectorIndex, alphaRenderer))
		{
			DebugLog::Log(
				"event action skipped: action='%s' event=%s reason=renderer-target-mismatch target=%s",
				invocation.action.name.c_str(), invocation.event.c_str(),
				invocation.action.renderer.c_str());
			continue;
		}
		const std::string identity =
			EventActionLauncher::ActionIdentity(invocation.action);
		const auto existing = latest.find(identity);
		if (existing != latest.end())
		{
			DebugLog::Log(
				"event action batch deduplicated: role=%s older_action='%s' "
				"older_event=%s winner_action='%s' winner_event=%s",
				identity.c_str(), existing->second->action.name.c_str(),
				existing->second->event.c_str(), invocation.action.name.c_str(),
				invocation.event.c_str());
		}
		latest[identity] = &invocation;
	}

	for (const auto& pending : latest)
	{
		const std::string identity = pending.first;
		const UnifiedProfileRuntime::ActionInvocation invocation = *pending.second;
		const bool profileTransition = IsProfileTransitionEvent(invocation.event);
		bool superseded = false;
		const uint64_t generation = m_unifiedActionCoalescer.Schedule(identity, &superseded);
		if (superseded)
		{
			DebugLog::Log(
				"event action debounce superseded: action='%s' role=%s "
				"generation=%llu result=newest-trigger-wins owner=%p",
				invocation.action.name.c_str(), identity.c_str(),
				static_cast<unsigned long long>(generation), this);
		}
		const DWORD delayMs = static_cast<DWORD>(
			invocation.action.delaySeconds * 1000);
		DebugLog::Log("event action debounce scheduled: action='%s' event=%s "
			"reason=%s delay=%dms role=%s generation=%llu owner=%p",
			invocation.action.name.c_str(), invocation.event.c_str(),
			invocation.reason.c_str(), delayMs,
			identity.c_str(), static_cast<unsigned long long>(generation), this);
		if (!invocation.action.profileActivations.empty())
		{
			m_pendingProfileActivations[identity] =
				{ invocation, generation, GetTickCount64() + delayMs };
			continue;
		}
		const bool stateDependent = invocation.aspectRevision || !invocation.stateInputs.empty() ||
			RendererProfileConfig::IsStateSection(invocation.event);
		m_unifiedActionWorkers.emplace_back([this, invocation, configPath, stateDependent,
			delayMs, identity, generation, profileTransition,
			profileDebounceGeneration]()
			{
				if (m_unifiedActionCancelEvent &&
					WaitForSingleObject(m_unifiedActionCancelEvent, delayMs) ==
					WAIT_TIMEOUT)
				{
					if (profileTransition)
					{
						std::unique_lock<std::mutex> launchLock(
							m_profileActionLaunchMutex);
						if (profileDebounceGeneration !=
							m_profileActionDebounceGeneration.load())
						{
							DebugLog::Log(
								"event action debounce replaced profile batch: action='%s' role=%s",
								invocation.action.name.c_str(), identity.c_str());
							return;
						}
						if (!m_unifiedActionCoalescer.Claim(identity, generation))
						{
							DebugLog::Log(
								"event action debounce skipped: action='%s' role=%s generation=%llu reason=newer-role-owner",
								invocation.action.name.c_str(), identity.c_str(),
								static_cast<unsigned long long>(generation));
							return;
						}
						DebugLog::Log(
							"event action debounce claimed: action='%s' role=%s generation=%llu result=serialized-profile-launch",
							invocation.action.name.c_str(), identity.c_str(),
							static_cast<unsigned long long>(generation));
						if (stateDependent && !m_profileRuntime.IsCurrentActionInvocation(invocation))
							return;
						m_profileActionProcessActive.store(true);
						EventActionLauncher::Launch(invocation.action, configPath, true,
							reinterpret_cast<uintptr_t>(m_unifiedActionCancelEvent));
						m_profileActionProcessActive.store(false);
					}
					else if (m_unifiedActionCoalescer.Claim(identity, generation))
					{
						DebugLog::Log(
							"event action debounce claimed: action='%s' role=%s "
							"generation=%llu result=launching",
							invocation.action.name.c_str(), identity.c_str(),
							static_cast<unsigned long long>(generation));
						if (!stateDependent || m_profileRuntime.IsCurrentActionInvocation(invocation))
							EventActionLauncher::Launch(invocation.action, configPath);
					}
					else
					{
						DebugLog::Log(
							"event action debounce skipped: action='%s' role=%s "
							"generation=%llu reason=newer-role-owner",
							invocation.action.name.c_str(), identity.c_str(),
							static_cast<unsigned long long>(generation));
					}
				}
				else
				{
					DebugLog::Log(
						"event action debounce cancelled: action='%s' role=%s "
						"event=%s reason=shutdown-or-reload",
						invocation.action.name.c_str(), identity.c_str(),
						invocation.event.c_str());
				}
			});
	}
	ArmProfileActivationTimer();
}


// Run on the existing one-second timer, independent of overlay visibility.
// An unsubscribed session never polls the plugin or schedules any actions.
void CVideoProcessorDlg::PublishSettledVideoDelay()
{
	const auto* renderer = dynamic_cast<const LibplaceboPluginVideoRenderer*>(m_videoRenderer.get());
	if (!renderer || m_osdPlaybackSession.CurrentPhase() != OsdPlaybackSession::Phase::Counting ||
		!m_captureDevice || !m_captureDeviceVideoState)
	{
		m_videoDelay.Arm(0);
		return;
	}
	ObservedVideoDelayV1 sample{};
	if (!renderer->GetObservedVideoDelay(sample)) return;
	const int ms = m_videoDelay.Observe(sample);
	if (!ms) return;
	std::vector<UnifiedProfileRuntime::ActionInvocation> actions;
	std::string error;
	const auto values = [ms](const std::string& name, std::string& value) {
		if (name != "video_delay_ms") return false;
		value = std::to_string(ms);
		return true;
	};
	if (!m_profileRuntime.CollectActionInvocations("renderer.delay_ready", "measured",
		nullptr, m_profileRuntime.GetSnapshot(), actions, error, values))
	{
		DebugLog::Log("renderer.delay_ready action failed: %s", error.c_str());
		return;
	}
	ScheduleUnifiedProfileActions(actions);
}

void CVideoProcessorDlg::PublishUnifiedProfileEvent(const std::string& event,
	const std::string& reason,
	const std::shared_ptr<const UnifiedProfileRuntime::Snapshot>& previous,
	const std::shared_ptr<const UnifiedProfileRuntime::Snapshot>& current)
{
	std::vector<UnifiedProfileRuntime::ActionInvocation> actions;
	std::string error;
	if (!m_profileRuntime.CollectActionInvocations(event, reason, previous,
		current, actions, error))
	{
		DebugLog::Log("unified action event '%s' was not published: %s",
			event.c_str(), error.c_str());
		return;
	}
	ScheduleUnifiedProfileActions(actions);
}


void CVideoProcessorDlg::BuildPushRestartVideoState()
{
	if (!m_captureDeviceVideoState)
		return;

	const bool rendererAcceptedState = BuildPushVideoState();

	if (!rendererAcceptedState)
	{
		m_wantToRestartRenderer = true;
		UpdateState();
	}
}

void CVideoProcessorDlg::ObserveEotfTransition(
	EOTF observed, bool valid, const char* source)
{
	if (!m_enableEotfChangeRestart ||
		m_rendererState != RendererState::RENDERSTATE_RENDERING ||
		!m_videoRenderer || m_videoRenderer->SupportsDynamicVideoState())
	{
		return;
	}

	const EotfTransitionResult result =
		m_eotfTransition.Observe(observed, valid, GetTickCount64());
	const CStringA activeText(ToString(result.active));
	const CStringA candidateText(ToString(result.candidate));
	const char* active = activeText.GetString();
	const char* candidate = candidateText.GetString();
	switch (result.action)
	{
	case EotfTransitionAction::CandidateStarted:
		DebugLog::Log(
			"EOTF transition candidate: source=%s active=%s candidate=%s "
			"observations=%u settling_ms=%llu",
			source, active, candidate, result.matchingObservations,
			static_cast<unsigned long long>(
				EotfTransitionStabilizer::DefaultSettlingWindowMs));
		SetTimer(EOTF_CHANGE_RESTART_TIMER_ID, 1000, nullptr);
		break;
	case EotfTransitionAction::CandidateChanged:
		DebugLog::Log(
			"EOTF transition candidate replaced: source=%s active=%s "
			"candidate=%s observations=%u action=restart-settling-window",
			source, active, candidate, result.matchingObservations);
		SetTimer(EOTF_CHANGE_RESTART_TIMER_ID, 1000, nullptr);
		break;
	case EotfTransitionAction::CandidateConfirmed:
		DebugLog::Log(
			"EOTF transition confirmed: source=%s active=%s candidate=%s "
			"observations=%u action=await-settling-window",
			source, active, candidate, result.matchingObservations);
		break;
	case EotfTransitionAction::CandidateCancelled:
		DebugLog::Log(
			"EOTF transition cancelled: source=%s active=%s candidate=%s "
			"observations=%u action=retain-renderer",
			source, active, candidate, result.matchingObservations);
		KillTimer(EOTF_CHANGE_RESTART_TIMER_ID);
		break;
	case EotfTransitionAction::ObservationCoalesced:
		DebugLog::Log(
			"EOTF transition observation coalesced: source=%s active=%s "
			"candidate=%s observations=%u",
			source, active, candidate, result.matchingObservations);
		break;
	default:
		break;
	}
}


void CVideoProcessorDlg::ScheduleNewLldvRendererRestart()
{
	if (!m_videoRenderer)
		return;

	// If confirmation arrives before the renderer reaches RENDERING, carry
	// the request into OnMessageRendererStateChange instead of dropping it.
	if (m_rendererState != RendererState::RENDERSTATE_RENDERING)
	{
		m_lldvRestartPending = true;
		DebugLog::Log(
			"New LLDV promotion: candidate confirmed during renderer startup; PQ restart queued");
		return;
	}

	if (m_lldvChangeRestartDelaySeconds >= 0)
		return;

	m_lldvChangeRestartDelaySeconds = 2;
	SetTimer(LLDV_CHANGE_RESTART_TIMER_ID, 1000, nullptr);
	DebugLog::Log(
		"New LLDV promotion: candidate confirmed; scheduling PQ renderer restart in 2 seconds");
}


void CVideoProcessorDlg::_FatalError(int line, const std::string& functionName, const CString& error)
{
	CString s;
	s.Format(
		_T("%s\r\n\rFile: VideoProcessorDlg.cpp:%i\r\nFunction: %s"),
		error, line, CString(functionName.c_str()));

	::MessageBox(nullptr, s, TEXT("Fatal error"), MB_OK | MB_ICONERROR | MB_SYSTEMMODAL);

	if (m_videoRenderer || m_rendererRetirementPending)
	{
		DebugLog::Log(
			"Fatal termination deferred through renderer stop/retirement state machine");
		OnClose();
		return;
	}
	CDialog::EndDialog(S_FALSE);
}

//
// CDialog
//


void CVideoProcessorDlg::DoDataExchange(CDataExchange* pDX)
{
	CDialog::DoDataExchange(pDX);

	// Capture device group
	DDX_Control(pDX, IDC_CAPTURE_DEVICE_COMBO, m_captureDeviceCombo);
	DDX_Control(pDX, IDC_CAPTURE_INPUT_COMBO, m_captureInputCombo);
	DDX_Control(pDX, IDC_CAPTURE_STATE_STATIC, m_captureDeviceStateText);
	DDX_Control(pDX, IDC_CAPTURE_RESTART_BUTTON, m_captureDeviceRestartButton);
	DDX_Control(pDX, IDC_CAPTURE_DEVICE_OTHER_LIST, m_captureDeviceOtherList);

	// Input group
	DDX_Control(pDX, IDC_INPUT_LOCKED_STATIC, m_inputLockedText);
	DDX_Control(pDX, IDC_INPUT_DISPLAY_MODE_STATIC, m_inputDisplayModeText);
	DDX_Control(pDX, IDC_INPUT_ENCODING_STATIC, m_inputEncodingText);
	DDX_Control(pDX, IDC_INPUT_BIT_DEPTH_STATIC, m_inputBitDepthText);
	DDX_Control(pDX, IDC_INPUT_VIDEO_FRAME_COUNT_STATIC, m_inputVideoFrameCountText);
	DDX_Control(pDX, IDC_INPUT_VIDEO_FRAME_MISSED_STATIC, m_inputVideoFrameMissedText);
	DDX_Control(pDX, IDC_INPUT_LATENCY_MS_STATIC, m_inputLatencyMsText);

	// Captured video group
	DDX_Control(pDX, IDC_VIDEO_VALID_STATIC, m_videoValidText);
	DDX_Control(pDX, IDC_VIDEO_DISPLAY_MODE_STATIC, m_videoDisplayModeText);
	DDX_Control(pDX, IDC_VIDEO_PIXEL_FORMAT_STATIC, m_videoPixelFormatText);
	DDX_Control(pDX, IDC_VIDEO_EOTF_STATIC, m_videoEotfText);
	DDX_Control(pDX, IDC_VIDEO_COLORSPACE_STATIC, m_videoColorSpaceText);

	// Timing clock group
	DDX_Control(pDX, IDC_TIMING_CLOCK_DESCRIPTION_STATIC, m_timingClockDescriptionText);
	DDX_Control(pDX, IDC_TIMING_CLOCK_FRAME_OFFSET_EDIT, m_timingClockFrameOffsetEdit);
	DDX_Control(pDX, IDC_TIMING_CLOCK_FRAME_OFFSET_AUTO_CHECK, m_timingClockFrameOffsetAutoCheck);

	// colorSpace group
	DDX_Control(pDX, IDC_COLORSPACE_CONTAINER_COMBO, m_colorspaceContainerCombo);

	// HDR colorSpace group
	DDX_Control(pDX, IDC_HDR_COLORSPACE_R_EDIT, m_hdrColorspaceREdit);
	DDX_Control(pDX, IDC_HDR_COLORSPACE_G_EDIT, m_hdrColorspaceGEdit);
	DDX_Control(pDX, IDC_HDR_COLORSPACE_B_EDIT, m_hdrColorspaceBEdit);
	DDX_Control(pDX, IDC_HDR_COLORSPACE_WP_EDIT, m_hdrColorspaceWPEdit);
	DDX_Control(pDX, IDC_HDR_COLORSPACE_COMBO, m_hdrColorspaceCombo);

	// HDR luminance group
	DDX_Control(pDX, IDC_HDR_LUMINANCE_MAXCLL_EDIT, m_hdrLuminanceMaxCll);
	DDX_Control(pDX, IDC_HDR_LUMINANCE_MAXFALL_EDIT, m_hdrLuminanceMaxFall);
	DDX_Control(pDX, IDC_HDR_LUMINANCE_MASTER_MIN_EDIT, m_hdrLuminanceMasterMin);
	DDX_Control(pDX, IDC_HDR_LUMINANCE_MASTER_MAX_EDIT, m_hdrLuminanceMasterMax);
	DDX_Control(pDX, IDC_HDR_LUMINANCE_COMBO, m_hdrLuminanceCombo);

	// CIE1931 graph
	DDX_Control(pDX, IDC_CIE1931XY_GRAPH, m_colorspaceCie1931xy);

	// Renderer group
	DDX_Control(pDX, IDC_RENDERER_COMBO, m_rendererCombo);
	DDX_Control(pDX, IDC_RENDERER_DETAIL_STRING_STATIC, m_rendererDetailStringStatic);
	DDX_Control(pDX, IDC_RENDERER_RESTART_BUTTON, m_rendererRestartButton);
	DDX_Control(pDX, IDC_RENDERER_STATE_STATIC, m_rendererStateText);
	DDX_Control(pDX, IDC_RENDERER_WINDOWED_VIDEO_WINDOW, m_windowedVideoWindow);

	// Renderer Queue group
	DDX_Control(pDX, IDC_RENDERER_VIDEO_FRAME_USE_QUEUE_CHECK, m_rendererVideoFrameUseQeueueCheck);
	DDX_Control(pDX, IDC_RENDERER_SCENE_CORRECTION_MODE_COMBO, m_rendererSceneCorrectionModeCombo);
	DDX_Control(pDX, IDC_RENDERER_VIDEO_FRAME_QUEUE_SIZE_STATIC, m_rendererVideoFrameQueueSizeText);
	DDX_Control(pDX, IDC_RENDERER_VIDEO_FRAME_QUEUE_SIZE_MAX_EDIT, m_rendererVideoFrameQueueSizeMaxEdit);
	DDX_Control(pDX, IDC_RENDERER_DROPPED_FRAME_COUNT_STATIC, m_rendererDroppedFrameCountText);
	DDX_Control(pDX, IDC_RENDERER_RESET_BUTTON, m_rendererResetButton);
	DDX_Control(pDX, IDC_RENDERER_RESET_AUTO_CHECK, m_rendererResetAutoCheck);

	// Renderer Video conversion group
	DDX_Control(pDX, IDC_RENDERER_VIDEO_CONVERSION_COMBO, m_rendererVideoConversionCombo);

	// Renderer DirectShow override group
	DDX_Control(pDX, IDC_RENDERER_DIRECTSHOW_START_STOP_TIME_METHOD_COMBO, m_rendererDirectShowStartStopTimeMethodCombo);
	DDX_Control(pDX, IDC_RENDERER_DIRECTSHOW_NOMINAL_RANGE_COMBO, m_rendererNominalRangeCombo);
	DDX_Control(pDX, IDC_RENDERER_DIRECTSHOW_TRANSFER_FUNCTION_COMBO, m_rendererTransferFunctionCombo);
	DDX_Control(pDX, IDC_RENDERER_DIRECTSHOW_TRANSFER_MATRIX_COMBO, m_rendererTransferMatrixCombo);
	DDX_Control(pDX, IDC_RENDERER_DIRECTSHOW_PRIMARIES_COMBO, m_rendererPrimariesCombo);

	// Renderer latency (ms) group
	DDX_Control(pDX, IDC_RENDERER_LATENCY_TO_VP_STATIC, m_rendererLatencyToVPText);
	DDX_Control(pDX, IDC_RENDERER_LATENCY_DS_LEAD_STATIC, m_rendererLatencyDsLeadText);
	DDX_Control(pDX, IDC_RENDERER_LATENCY_TO_DS_STATIC, m_rendererLatencyToDSText);

	// Renderer output group
	DDX_Control(pDX, IDC_RENDERER_FULL_SCREEN_CHECK, m_rendererFullscreenCheck);
	DDX_Control(pDX, IDC_FULLSCREENMODE_COMBO, m_fullScreenModeCombo);
}



//// Called when the dialog box is initialized
BOOL CVideoProcessorDlg::OnInitDialog()
{

		if (!CDialog::OnInitDialog())
		return FALSE;

	// VideoProcessor is commonly started from an elevated launcher while
	// automation clients run at normal integrity. Permit only the dedicated
	// shortcut request; ordinary cross-integrity keyboard/window messages remain
	// blocked by UIPI. The handler accepts only exact configured accelerators.
	if (!::ChangeWindowMessageFilterEx(GetSafeHwnd(),
		WM_MESSAGE_EXTERNAL_SHORTCUT, MSGFLT_ALLOW, nullptr))
	{
		DebugLog::Log(
			"External shortcut message filter unavailable: error=%lu",
			::GetLastError());
	}

	const HWND resetWakeWindow = GetSafeHwnd();
	m_rendererResetCoordinator =
		std::make_unique<RendererResetCoordinator>(
			[resetWakeWindow]()
			{
				return resetWakeWindow &&
					::PostMessage(
					resetWakeWindow,
					WM_MESSAGE_RENDERER_RESET_REQUEST,
					0, 0) != FALSE;
			},
			[]()
			{
				return static_cast<uint64_t>(GetTickCount64());
			});
	m_rendererIngressState =
		m_rendererResetCoordinator->GetIngressState();

	// The generated AFX_DIALOG_LAYOUT table moves unrelated labels and controls
	// when the dialog is resized.  This application has one resizable surface:
	// the video host.  Keep every other control at its resource position.
	EnableDynamicLayout(FALSE);

	CString title;
	const std::wstring buildIdentity = BuildIdentityPolicy::Format(
		VERSION_BRANCH, VERSION_COMMIT_SHORT, VERSION_DESCRIBE, VERSION_DIRTY);
	title.Format(_T("VideoProcessor (%s)"), buildIdentity.c_str());
	SetWindowText(title.GetBuffer());

	SetIcon(m_hIcon, FALSE);

	// Set initial dialog size as minimum size
	CRect rectWindow;
	GetWindowRect(rectWindow);
	m_minDialogSize = rectWindow.Size();
	CaptureFixedDialogLayout();

	// Empty popup menus
	m_captureDeviceCombo.ResetContent();

	// Disable the interface
	m_captureDeviceCombo.EnableWindow(FALSE);
	m_captureInputCombo.EnableWindow(FALSE);

	// Get all renderers
	RebuildRendererCombo();

	//
	// Fill renderer selection boxes
	//

	for (auto p : COLOLORSPACE_CONTAINER_OPTIONS)
	{
		int index = m_colorspaceContainerCombo.AddString(p.first);
		m_colorspaceContainerCombo.SetItemData(index, (int)p.second);

		if (p.second == m_directShowContainerColorSpace)
			m_colorspaceContainerCombo.SetCurSel(index);
	}

	for (auto p : HDR_COLORSPACE_OPTIONS)
	{
		int index = m_hdrColorspaceCombo.AddString(p.first);
		m_hdrColorspaceCombo.SetItemData(index, (int)p.second);

		if (p.second == m_directShowHDRColorSpaceOption)
			m_hdrColorspaceCombo.SetCurSel(index);
	}

	for (auto p : HDR_LUMINANCE_OPTIONS)
	{
		int index = m_hdrLuminanceCombo.AddString(p.first);
		m_hdrLuminanceCombo.SetItemData(index, (int)p.second);

		if (p.second == m_directShowHDRLuminanceOption)
			m_hdrLuminanceCombo.SetCurSel(index);
	}

	for (auto p : RENDERER_DIRECTSHOW_START_STOP_TIME_OPTIONS)
	{
		int index = m_rendererDirectShowStartStopTimeMethodCombo.AddString(ToString(p));
		m_rendererDirectShowStartStopTimeMethodCombo.SetItemData(index, (int)p);

		if (p == m_defaultDSSSTimeMethod)
			m_rendererDirectShowStartStopTimeMethodCombo.SetCurSel(index);
	}

	for (const auto& p : DIRECTSHOW_NOMINAL_RANGE_OPTIONS)
	{
		int index = m_rendererNominalRangeCombo.AddString(p.first);
		m_rendererNominalRangeCombo.SetItemData(index, p.second);

		if (p.second == m_defaultNominalRange)
			m_rendererNominalRangeCombo.SetCurSel(index);
	}

	for (const auto& p : DIRECTSHOW_TRANSFER_FUNCTION_OPTIONS)
	{
		int index = m_rendererTransferFunctionCombo.AddString(p.first);
		m_rendererTransferFunctionCombo.SetItemData(index, (int)p.second);

		if (p.second == m_defaultTransferFunction)
			m_rendererTransferFunctionCombo.SetCurSel(index);
	}

	for (const auto& p : DIRECTSHOW_TRANSFER_MATRIX_OPTIONS)
	{
		int index = m_rendererTransferMatrixCombo.AddString(p.first);
		m_rendererTransferMatrixCombo.SetItemData(index, (int)p.second);

		if (p.second == m_defaultTransferMatrix)
			m_rendererTransferMatrixCombo.SetCurSel(index);
	}

	for (const auto& p : DIRECTSHOW_PRIMARIES_OPTIONS)
	{
		int index = m_rendererPrimariesCombo.AddString(p.first);
		m_rendererPrimariesCombo.SetItemData(index, (int)p.second);

		if (p.second == m_defaultPrimaries)
			m_rendererPrimariesCombo.SetCurSel(index);
	}

	for (const auto& p : RENDERER_VIDEO_CONVERSION)
	{
		int index = m_rendererVideoConversionCombo.AddString(ToString(p));
		m_rendererVideoConversionCombo.SetItemData(index, (int)p);

		if (p == m_directShowVideoConversionOverride)
			m_rendererVideoConversionCombo.SetCurSel(index);
	}

	m_rendererSceneCorrectionModeCombo.AddString(TEXT("Off"));
	m_rendererSceneCorrectionModeCombo.AddString(TEXT("On"));

	//for (const auto& p : FULLSCREEN_MODES)
	//{
	//	int index = m_fullScreenModeCombo.AddString(p.c_str);
	//	 m_fullScreenModeCombo.SetItemData(index, p.c_str);

	//	if (m_windowedFullScreenMode == false)
	//		m_fullScreenModeCombo.SetCurSel(0);

	//	if (m_windowedFullScreenMode == true)
	//		m_fullScreenModeCombo.SetCurSel(1);

	//}

	m_fullScreenModeCombo.AddString(L"Exclusive");
	m_fullScreenModeCombo.AddString(L"Windowed");
	if (m_windowedFullScreenMode == false)
		m_fullScreenModeCombo.SetCurSel(0);
	if (m_windowedFullScreenMode == true)
		m_fullScreenModeCombo.SetCurSel(1);


	// Start discovery services.
	// A machine may have hardware from one vendor, the other, or both. A
	// vendor runtime that is not installed is a normal condition here, so a
	// failing backend is logged and the remaining backends still run.
	try
	{
		m_blackMagicDeviceDiscoverer->Start();
	}
	catch (const std::exception& exception)
	{
		DebugLog::Log("DeckLink discovery unavailable: %s", exception.what());
	}

	try
	{
		m_magewellDeviceDiscoverer->Start();
	}
	catch (const std::exception& exception)
	{
		DebugLog::Log("Magewell discovery unavailable: %s", exception.what());
	}

	const CString magewellUnavailable = MagewellBackend::UnavailableMessage(m_initialCaptureDevice);
	if (!magewellUnavailable.IsEmpty())
    {
		m_captureDeviceStateText.SetWindowText(magewellUnavailable);
		DebugLog::Log("%S", magewellUnavailable.GetString());
    }
	m_accelerator = CreateConfiguredAccelerators(
		m_shaderShortcutRules,
		m_shaderShortcutKeys,
		m_displayRuleShortcutRules,
		m_rendererShortcutIndices,
		m_unifiedProfileShortcutKeys,
		m_configuredAccelerators);
	if (!m_accelerator)
		FatalError(TEXT("Failed to create accelerator table"));
	StartGlobalShortcutObserver();
	if (!m_hideUI && m_interfaceMode == ApplicationInterface::Mode::Modern)
		StartConfigurationEditorInTray();

	CaptureGUIClear();
	RenderGUIClear();
	m_rendererDetailStringStatic.ShowWindow(SW_HIDE);

	m_rendererVideoFrameQueueSizeMaxEdit.SetWindowText(m_defaultQueueSize);
	m_timingClockFrameOffsetEdit.SetWindowText(m_defaultFrameOffset);
	m_rendererVideoFrameUseQeueueCheck.SetCheck(true);
	UpdateSceneCorrectionModeUi();
	UpdateRendererBackendUi();
	m_rendererResetAutoCheck.SetCheck(true);
	m_rendererFullscreenCheck.SetCheck(m_hideUI ? BST_UNCHECKED : m_rendererFullScreenStart);

	m_timingClockFrameOffsetAutoCheck.SetCheck(m_frameOffsetAutoStart);
	OnBnClickedTimingClockFrameOffsetAutoCheck();

	// Start timers
	const ULONGLONG initialUiTick = GetTickCount64();
	m_lastUiMessageTick.store(initialUiTick, std::memory_order_release);
	m_lastUiPaintTick.store(initialUiTick, std::memory_order_release);
	if (m_livenessWatchdogStopEvent &&
		!m_livenessWatchdogThread.joinable())
	{
		ResetEvent(m_livenessWatchdogStopEvent);
		m_livenessWatchdogThread =
			std::thread(&CVideoProcessorDlg::LivenessWatchdogWorker, this);
	}
    if (auto* systemMenu = GetSystemMenu(FALSE))
    {
        systemMenu->AppendMenu(MF_SEPARATOR);
        systemMenu->AppendMenu(MF_STRING, UpdateLauncher::MenuCommand, L"Check for updates...");
        systemMenu->AppendMenu(MF_SEPARATOR);
        systemMenu->AppendMenu(MF_STRING, CaptureAnalysisDiagnosticsMenuCommand,
            L"Capture analysis diagnostics...");
        systemMenu->AppendMenu(MF_STRING,
            CaptureAnalysisDiagnosticsWithFramesMenuCommand,
            L"Capture analysis diagnostics with input frames...");
    }
    SetTimer(UpdateLauncher::StartupTimer, 30000, nullptr);
	SetTimer(TIMER_ID_1SECOND, 1000, nullptr);
	// Active-picture analysis remains sparse on the conversion worker. This
	// cheap generation poll only consumes a published change, bounding NLS
	// mapping reaction without putting image analysis on the UI thread.
	SetTimer(SHADER_RULE_REFRESH_TIMER_ID,
		SHADER_RULE_REFRESH_INTERVAL_MS, nullptr);
	if (m_configurationChangedEvent)
		SetTimer(CONFIGURATION_LIVE_APPLY_TIMER_ID,
			CONFIGURATION_LIVE_APPLY_INTERVAL_MS, nullptr);
	
	// Stats overlay will be created lazily on first toggle (Ctrl+I)
	// No initialization needed here

	
	if (m_hideUI)
		ApplyNoUiLayout();
	else if (m_interfaceMode == ApplicationInterface::Mode::Modern)
		InitializeModernInterface();

	// If requested, minimize after the startup layout is applied.
	if (m_startMinimized) {
		ShowWindow(SW_MINIMIZE);
	}
	wchar_t computerName[256] = {};
	DWORD computerNameLength = ARRAYSIZE(computerName);
	std::wstring installationDirectory;
	if (!GetComputerNameW(computerName, &computerNameLength) ||
		!GetApplicationDirectory(installationDirectory))
	{
		DebugLog::Log("Configuration RPC unavailable: could not identify this VP installation");
	}
	else
	{
		std::wstring identitySource(computerName, computerNameLength);
		identitySource += L'|';
		identitySource += installationDirectory;
		uint64_t identityHash = 1469598103934665603ull;
		for (wchar_t character : identitySource)
		{
			identityHash ^= static_cast<uint16_t>(std::towlower(character));
			identityHash *= 1099511628211ull;
		}
		std::ostringstream identity;
		identity << std::hex << identityHash;
		const ConfigurationRpcServer::DiscoveryInfo info{
			identity.str(), ConfigurationRpcUtf8(std::wstring(computerName,
				computerNameLength)), ConfigurationRpcUtf8(VERSION_DESCRIBE) };
		std::string rpcError;
		if (!m_configurationRpcServer.Start(GetSafeHwnd(),
			WM_MESSAGE_CONFIGURATION_RPC_REQUEST, info, rpcError))
			DebugLog::Log("Configuration RPC unavailable: %s", rpcError.c_str());
		else
			DebugLog::Log("Configuration RPC listening on private IPv4 peers, TCP port %u, UDP discovery port %u, instance=%s",
				ConfigurationRpcServer::Port,
				ConfigurationRpcServer::DiscoveryPort,
				info.instanceId.c_str());
	}
	
	if (m_profileRuntime.IsInitialized())
	{
		std::vector<UnifiedProfileRuntime::ActionInvocation> actions;
		std::string error;
		if (m_profileRuntime.CollectStartupActionInvocations(actions, error))
			ScheduleUnifiedProfileActions(actions);
		else
			DebugLog::Log("startup action evaluation failed: %s", error.c_str());
	}

	return TRUE;
}


BOOL CVideoProcessorDlg::PreTranslateMessage(MSG* pMsg)
{
	m_lastUiMessageTick.store(GetTickCount64(), std::memory_order_release);
	const bool keyDown = pMsg->message == WM_KEYDOWN ||
		pMsg->message == WM_SYSKEYDOWN;
	const bool keyUp = pMsg->message == WM_KEYUP ||
		pMsg->message == WM_SYSKEYUP;
	const WORD virtualKey = static_cast<WORD>(pMsg->wParam);
	const bool control = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
	const bool alt = (::GetKeyState(VK_MENU) & 0x8000) != 0;
	const bool shift = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
	const bool rightAlt = (::GetKeyState(VK_RMENU) & 0x8000) != 0;
	const bool guardedShaderShortcut = m_shaderShortcutKeys.find(virtualKey) !=
		m_shaderShortcutKeys.end();
	const bool repeat = (static_cast<ULONG_PTR>(pMsg->lParam) &
		(1ull << 30)) != 0;
	if (keyDown && MatchesSubtitleShortcut(virtualKey, control, shift, alt) &&
		m_rendererState == RendererState::RENDERSTATE_RENDERING && m_videoRenderer)
	{
		if (!repeat)
			AdvanceSubtitlePreviewMode();
		return TRUE;
	}
	if (keyDown && virtualKey == VK_SPACE && !repeat && !control && !alt &&
		!shift && m_activeOutputSweepRunning)
	{
		ToggleActiveOutputSweepPause();
		return TRUE;
	}
	if (keyUp)
	{
		for (const ACCEL& accelerator : m_configuredAccelerators)
		{
			if (accelerator.cmd == ID_COMMAND_TOGGLE_NO_UI &&
				accelerator.key == virtualKey)
			{
				m_noUiToggleShortcutLatched = false;
				break;
			}
		}
	}
	if (keyDown && repeat)
	{
		for (const ACCEL& accelerator : m_configuredAccelerators)
		{
			if (accelerator.cmd == ID_COMMAND_CAPTURE_RENDERED_OUTPUT &&
				accelerator.key == virtualKey &&
				ConfigurationLiveApply::ShortcutModifiersMatch(
					(accelerator.fVirt & FCONTROL) != 0,
					(accelerator.fVirt & FALT) != 0,
					(accelerator.fVirt & FSHIFT) != 0,
					control, alt, shift))
			{
				DebugLog::Log(
					"Rendered-output capture shortcut suppressed held-key auto-repeat");
				return TRUE;
			}
		}
	}
	if (m_shaderShortcutDebounce.ProcessPhysicalKey(virtualKey, keyDown, keyUp,
		repeat, guardedShaderShortcut))
	{
		m_shaderShortcutDebounce.Touch(GetTickCount64());
		if (m_shaderShortcutDebounce.HasPending())
		{
			KillTimer(SHADER_SHORTCUT_DEBOUNCE_TIMER_ID);
			SetTimer(SHADER_SHORTCUT_DEBOUNCE_TIMER_ID,
				SHADER_SHORTCUT_DEBOUNCE_MS, nullptr);
		}
		DebugLog::Log(
			"Keyboard shader shortcut auto-repeat retained pending intent vk=0x%02x shift=%d ctrl=%d alt=%d",
			static_cast<unsigned int>(virtualKey),
			shift ? 1 : 0, control ? 1 : 0, alt ? 1 : 0);
		return TRUE;
	}
	if (keyUp && guardedShaderShortcut &&
		m_shaderShortcutDebounce.HasPending())
	{
		m_shaderShortcutDebounce.Touch(GetTickCount64());
		KillTimer(SHADER_SHORTCUT_DEBOUNCE_TIMER_ID);
		SetTimer(SHADER_SHORTCUT_DEBOUNCE_TIMER_ID,
			SHADER_SHORTCUT_DEBOUNCE_MS, nullptr);
	}
	const bool diagnosticKey =
		keyDown &&
		(pMsg->wParam == 'I' || pMsg->wParam == VK_F4 ||
			pMsg->wParam == VK_RETURN);
	if (diagnosticKey)
	{
		DebugLog::Log(
			"Keyboard message: phase=pretranslate message=0x%04x vk=0x%02x ctrl=%d alt=%d right_alt=%d age_ms=%lu target=%p dialog=%p foreground=%p focus=%p renderer_state=%d generation=%u retirement_pending=%d reset_active=%d",
			pMsg->message,
			static_cast<unsigned int>(pMsg->wParam),
			control ? 1 : 0, alt ? 1 : 0, rightAlt ? 1 : 0,
			static_cast<unsigned long>(GetTickCount() - static_cast<DWORD>(GetMessageTime())),
			reinterpret_cast<void*>(pMsg->hwnd),
			reinterpret_cast<void*>(m_hWnd),
			reinterpret_cast<void*>(::GetForegroundWindow()),
			reinterpret_cast<void*>(::GetFocus()),
			static_cast<int>(m_rendererState),
			m_rendererGeneration.load(std::memory_order_acquire),
			m_rendererRetirementPending ? 1 : 0,
			RendererResetOperationInProgress() ? 1 : 0);
	}
	// Handle accelerator combinations.
	if (TranslateConfiguredAccelerator(pMsg))
	{
		if (diagnosticKey)
			DebugLog::Log("Keyboard message: phase=pretranslate result=accelerator-consumed vk=0x%02x",
				static_cast<unsigned int>(pMsg->wParam));
		return TRUE;
	}
	if (ConfigurationLiveApply::ShouldConsumeUnmatchedModifiedEnter(
		keyDown, virtualKey, control, alt, shift))
	{
		DebugLog::Log(
			"Keyboard message: phase=pretranslate result=unmatched-modified-enter-consumed vk=0x%02x ctrl=%d alt=%d right_alt=%d shift=%d",
			static_cast<unsigned int>(virtualKey), control ? 1 : 0,
			alt ? 1 : 0, rightAlt ? 1 : 0, shift ? 1 : 0);
		return TRUE;
	}
	if (diagnosticKey)
		DebugLog::Log("Keyboard message: phase=pretranslate result=not-consumed vk=0x%02x",
			static_cast<unsigned int>(pMsg->wParam));

	return CDialog::PreTranslateMessage(pMsg);
}
BOOL CVideoProcessorDlg::TranslateConfiguredAccelerator(MSG* message)
{
	if (!ConfigurationLiveApply::MayDispatchForegroundPresentationShortcut(
		m_accelerator != nullptr, m_hideUI) || !message)
		return FALSE;

	if (message->message == WM_KEYDOWN || message->message == WM_SYSKEYDOWN)
	{
		const WORD virtualKey = static_cast<WORD>(message->wParam);
		const bool control = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
		const bool alt = (::GetKeyState(VK_MENU) & 0x8000) != 0;
		const bool shift = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
		const bool rightAlt = (::GetKeyState(VK_RMENU) & 0x8000) != 0;
		const ACCEL* matchedAccelerator = nullptr;
		bool rightAltFallback = false;
		for (const ACCEL& accelerator : m_configuredAccelerators)
		{
			if (accelerator.key == virtualKey &&
				ConfigurationLiveApply::ShortcutModifiersMatch(
					(accelerator.fVirt & FCONTROL) != 0,
					(accelerator.fVirt & FALT) != 0,
					(accelerator.fVirt & FSHIFT) != 0,
					control, alt, shift))
			{
				matchedAccelerator = &accelerator;
				break;
			}
		}
		if (!matchedAccelerator && rightAlt)
		{
			for (const ACCEL& accelerator : m_configuredAccelerators)
			{
				if (accelerator.cmd == ID_COMMAND_FULLSCREEN_TOGGLE &&
					accelerator.key == virtualKey &&
					ConfigurationLiveApply::FullscreenShortcutModifiersMatch(
						(accelerator.fVirt & FCONTROL) != 0,
						(accelerator.fVirt & FALT) != 0,
						(accelerator.fVirt & FSHIFT) != 0,
						control, alt, shift, rightAlt))
				{
					matchedAccelerator = &accelerator;
					rightAltFallback = true;
					break;
				}
			}
		}
		if (matchedAccelerator)
		{
			const ACCEL& accelerator = *matchedAccelerator;

			const ULONGLONG now = GetTickCount64();
			if (ConfigurationLiveApply::IsDuplicateBackgroundShortcut(
				m_lastBackgroundShortcutCommand, accelerator.cmd,
				now - m_lastBackgroundShortcutTick,
				BACKGROUND_SHORTCUT_DUPLICATE_WINDOW_MS))
			{
				m_lastBackgroundShortcutCommand = 0;
				m_lastBackgroundShortcutTick = 0;
				DebugLog::Log(
					"Keyboard message: suppressed duplicate background command=%u",
					static_cast<unsigned int>(accelerator.cmd));
				return TRUE;
			}

			if (accelerator.cmd == ID_COMMAND_CONFIG_EDITOR)
			{
				ToggleConfigurationEditor();
				return TRUE;
			}
			if (rightAltFallback)
			{
				DebugLog::Log(
					"Keyboard message: Right Alt normalized to fullscreen shortcut command=%u",
					static_cast<unsigned int>(accelerator.cmd));
				::SendMessageW(m_hWnd, WM_COMMAND,
					MAKEWPARAM(accelerator.cmd, 1), 0);
				return TRUE;
			}
		}
	}

	return ::TranslateAccelerator(m_hWnd, m_accelerator, message);
}
void CVideoProcessorDlg::OnOK()
{
	// Called if the user presses enter somewhere

	CWnd* pwndCtrl = GetFocus();
	int ctrl_ID = pwndCtrl->GetDlgCtrlID();

	switch (ctrl_ID)
	{
		case IDC_TIMING_CLOCK_FRAME_OFFSET_EDIT:
			UpdateTimingClockFrameOffset();
			break;

		case IDC_RENDERER_VIDEO_FRAME_QUEUE_SIZE_MAX_EDIT:
			if (m_videoRenderer)
			{
				const size_t capacity =
					GetRendererVideoFrameQueueSizeMax();
				if (m_activeRendererIsDirectShow)
				{
					m_directShowQueueCapacity = std::max<size_t>(1, capacity);
					const auto snapshot = m_profileRuntime.GetSnapshot();
					const auto desired = PublishRendererQueueLaunchDesired(
						RendererQueueLaunchBackend::DirectShow,
						m_directShowQueueCapacity,
						snapshot ? snapshot->generation : 0,
						"manual-queue-edit");
					if (const auto directShowRenderer =
						std::dynamic_pointer_cast<DirectShowVideoRenderer>(
							m_videoRenderer))
					{
						directShowRenderer->SetFrameQueueConstructionContract(
							desired.key.capacity,
							desired.effectiveRevision,
							desired.profileGeneration);
					}
					EvaluateDirectShowQueueLaunchContract(
						"manual-queue-edit");
					if (m_wantToRestartRenderer)
						UpdateState();
				}
				else
				{
					m_videoRenderer->SetFrameQueueMaxSize(capacity);
					RequestRendererReset(
						RendererResetReason::QueueSizeChange, false, 0);
				}
			}
			break;

		case IDC_HDR_LUMINANCE_MAXCLL_EDIT:
		case IDC_HDR_LUMINANCE_MAXFALL_EDIT:
		case IDC_HDR_LUMINANCE_MASTER_MIN_EDIT:
		case IDC_HDR_LUMINANCE_MASTER_MAX_EDIT:
			BuildPushRestartVideoState();
			break;

		default:
			m_wantToRestartRenderer = true;
			UpdateState();
	}

	// Don't call the super implmenetation as that will close the window
}


void CVideoProcessorDlg::OnPaint()
{
	m_lastUiPaintTick.store(GetTickCount64(), std::memory_order_release);
	if (IsIconic())
	{
		CPaintDC dc(this); // device context for painting

		SendMessage(WM_ICONERASEBKGND, reinterpret_cast<WPARAM>(dc.GetSafeHdc()), 0);

		// Center icon in client rectangle
		int cxIcon = GetSystemMetrics(SM_CXICON);
		int cyIcon = GetSystemMetrics(SM_CYICON);
		CRect rect;
		GetClientRect(&rect);
		int x = (rect.Width() - cxIcon + 1) / 2;
		int y = (rect.Height() - cyIcon + 1) / 2;

		// Draw the icon
		dc.DrawIcon(x, y, m_hIcon);
	}
	else
	{

		if (m_videoRenderer &&
			!RendererResetOperationInProgress())
		{
			
			try
			{
				m_videoRenderer->OnPaint();
			}
			catch (const std::runtime_error&)
			{
			
					//log some issue
			}
			 

		}
				
		

			CDialog::OnPaint();

		
		
	}
}


void CVideoProcessorDlg::CaptureFixedDialogLayout()
{
	m_fixedControlLayout.clear();
	if (!GetSafeHwnd())
		return;

	const HWND videoWindow = m_windowedVideoWindow.GetSafeHwnd();
	CRect clientRect;
	GetClientRect(&clientRect);
	m_initialClientSize = clientRect.Size();
	m_windowedVideoWindow.GetWindowRect(&m_initialVideoWindowRect);
	ScreenToClient(&m_initialVideoWindowRect);

	for (HWND child = ::GetWindow(GetSafeHwnd(), GW_CHILD);
		child != nullptr;
		child = ::GetWindow(child, GW_HWNDNEXT))
	{
		if (child == videoWindow)
			continue;

		CRect rect;
		::GetWindowRect(child, &rect);
		ScreenToClient(&rect);
		m_fixedControlLayout.push_back({ child, rect });
	}
}

void CVideoProcessorDlg::InitializeModernInterface(bool preserveWindowBounds)
{
	// The Classic resource and all of its handlers remain intact. Modern is a
	// presentation overlay created only after the existing runtime/controller
	// initialization has completed.
	const HWND videoWindow = m_windowedVideoWindow.GetSafeHwnd();
	for (HWND child = ::GetWindow(GetSafeHwnd(), GW_CHILD);
		child != nullptr; child = ::GetWindow(child, GW_HWNDNEXT))
	{
		if (child != videoWindow)
			::ShowWindow(child, SW_HIDE);
	}

	CRect desiredClient(0, 0,
		ModernOperatorLayout::DefaultClientWidth,
		ModernOperatorLayout::DefaultClientHeight);
	AdjustWindowRectEx(&desiredClient, GetStyle(), FALSE, GetExStyle());
	if (!preserveWindowBounds)
	{
		SetWindowPos(nullptr, 0, 0, desiredClient.Width(), desiredClient.Height(),
			SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER |
			SWP_FRAMECHANGED);
		CenterWindow();
	}
	m_minDialogSize = desiredClient.Size();

	if (!m_modernOperatorView.Create(this))
		FatalError(TEXT("Failed to create the Modern operator interface"));
	ApplyModernLayout();
	RefreshModernStatus();
}

void CVideoProcessorDlg::ApplyModernLayout()
{
	if (!m_modernOperatorView.GetSafeHwnd())
		return;
	CRect client;
	GetClientRect(&client);
	CClientDC screen(this);
	const auto layout = ModernOperatorLayout::Calculate(
		client.Width(), client.Height(), screen.GetDeviceCaps(LOGPIXELSX));
	m_modernOperatorView.SetWindowPos(&wndBottom, 0, 0,
		client.Width(), client.Height(), SWP_NOACTIVATE);
	m_windowedVideoWindow.SetWindowPos(&wndTop,
		layout.preview.x, layout.preview.y,
		layout.preview.width, layout.preview.height,
		SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

void CVideoProcessorDlg::RefreshModernStatus()
{
	if (!m_modernOperatorView.GetSafeHwnd())
		return;
	auto text = [](CWnd& window)
	{
		CString value;
		window.GetWindowText(value);
		return value.IsEmpty() ? CString(TEXT("---")) : value;
	};
	auto selected = [](CComboBox& combo)
	{
		CString value;
		const int index = combo.GetCurSel();
		if (index >= 0)
			combo.GetLBText(index, value);
		return value.IsEmpty() ? CString(TEXT("---")) : value;
	};
	auto capturedText = [](CWnd& window)
	{
		CString value;
		window.GetWindowText(value);
		const std::wstring normalized =
			ModernOperatorStatusPolicy::NormalizeCapturedValue(
				std::wstring(value.GetString(), value.GetLength()));
		return CString(normalized.c_str());
	};
	auto compactState = [](const CString& raw)
	{
		CString normalized(raw);
		normalized.MakeLower();
		if (normalized.Find(TEXT("fail")) >= 0 ||
			normalized.Find(TEXT("error")) >= 0)
			return CString(TEXT("Failed"));
		if (normalized.Find(TEXT("rendering")) >= 0)
			return CString(TEXT("Rendering"));
		if (normalized.Find(TEXT("waiting")) >= 0 ||
			normalized.Find(TEXT("start")) >= 0)
			return CString(TEXT("Starting"));
		if (normalized.Find(TEXT("stop")) >= 0)
			return CString(TEXT("Stopping"));
		if (normalized.Find(TEXT("ready")) >= 0)
			return CString(TEXT("Ready"));
		return raw.IsEmpty() ? CString(TEXT("---")) : raw;
	};
	auto refreshRate = [](const VideoStateComPtr& videoState)
	{
		CString value(TEXT("---"));
		if (videoState && videoState->valid && videoState->displayMode)
			value.Format(TEXT("%.3f fps"),
				videoState->displayMode->RefreshRateHz());
		return value;
	};
	auto displaySummary = [](const VideoStateComPtr& videoState,
		const CString& fallback)
	{
		if (!videoState || !videoState->valid || !videoState->displayMode)
			return fallback;

		const auto& mode = videoState->displayMode;
		CString value;
		value.Format(TEXT("%ux%u%c"), mode->FrameWidth(), mode->FrameHeight(),
			mode->IsInterlaced() ? TEXT('i') : TEXT('p'));
		if (mode->FrameWidth() == 1280 && mode->FrameHeight() == 720)
			value += TEXT(" - HD");
		else if (mode->FrameWidth() == 1920 && mode->FrameHeight() == 1080)
			value += TEXT(" - Full HD");
		else if (mode->FrameWidth() == 2048 && mode->FrameHeight() == 1556)
			value += TEXT(" - 2K FullFrame");
		else if (mode->FrameWidth() == 2048 && mode->FrameHeight() == 1080)
			value += TEXT(" - 2K DCI");
		else if (mode->FrameWidth() == 3840 && mode->FrameHeight() == 2160)
			value += TEXT(" - 4K UHDTV");
		else if (mode->FrameWidth() == 4096 && mode->FrameHeight() == 2160)
			value += TEXT(" - 4K DCI");
		return value;
	};
	auto hardwareValue = [](CString value)
	{
		const int separator = value.Find(TEXT(':'));
		if (separator >= 0)
			value = value.Mid(separator + 1);
		value.Trim();
		return value.IsEmpty() ? CString(TEXT("---")) : value;
	};
	auto pcieValueBelow = [](const CString& value, int minimum)
	{
		const int firstDigit = value.FindOneOf(TEXT("0123456789"));
		return firstDigit >= 0 && _ttoi(value.Mid(firstDigit)) < minimum;
	};

	ModernOperatorStatus status;
	status.captureDevice = selected(m_captureDeviceCombo);
	status.captureState = text(m_captureDeviceStateText);
	status.inputLock = text(m_inputLockedText);
	status.inputMode = displaySummary(
		m_captureDeviceVideoState, text(m_inputDisplayModeText));
	status.inputRate = refreshRate(m_captureDeviceVideoState);
	status.inputFormat = capturedText(m_inputEncodingText);
	status.inputBitDepth = capturedText(m_inputBitDepthText);
	status.inputFrames = text(m_inputVideoFrameCountText);
	status.inputMissed = text(m_inputVideoFrameMissedText);
	status.capturedValid = text(m_videoValidText);
	status.capturedMode = displaySummary(
		m_builtVideoState, capturedText(m_videoDisplayModeText));
	status.capturedRate = refreshRate(m_builtVideoState);
	status.capturedPixelFormat = capturedText(m_videoPixelFormatText);
	status.capturedPrimaries = capturedText(m_videoColorSpaceText);
	status.capturedTransfer = capturedText(m_videoEotfText);
	status.captureLatency = text(m_inputLatencyMsText);
	for (int index = 0; index < 4 && index < m_captureDeviceOtherList.GetCount(); ++index)
	{
		CString value;
		m_captureDeviceOtherList.GetText(index, value);
		status.hardware[index] = hardwareValue(value);
	}
	if (status.hardware[1] != TEXT("---") &&
		status.hardware[1].Left(1).CompareNoCase(TEXT("x")) != 0)
		status.hardware[1] = TEXT("x") + status.hardware[1];
	status.hardwareSpeedWarning = m_alwaysWarnPci ||
		pcieValueBelow(status.hardware[0], 2);
	status.hardwareWidthWarning = m_alwaysWarnPci ||
		pcieValueBelow(status.hardware[1], 4);
	status.maxCll = text(m_hdrLuminanceMaxCll);
	status.maxFall = text(m_hdrLuminanceMaxFall);
	status.masteringMin = text(m_hdrLuminanceMasterMin);
	status.masteringMax = text(m_hdrLuminanceMasterMax);
	if (m_builtVideoState && m_builtVideoState->valid && m_builtVideoState->dolbyVisionTunnel)
	{
		status.luminanceTitle = TEXT("DV luminance (nits)");
		status.luminanceState = TEXT("Waiting");
		status.luminanceLabels = { TEXT("Source min"), TEXT("Source max"),
			TEXT("Scene peak"), TEXT("Scene average") };
		status.maxCll = status.maxFall = status.masteringMin = status.masteringMax = TEXT("---");
		DolbyVisionLuminanceStatus dv;
		if (m_videoRenderer && m_rendererState == RendererState::RENDERSTATE_RENDERING &&
			m_videoRenderer->GetDolbyVisionLuminanceStatus(dv))
		{
			if (!dv.tunnelActive)
				status.luminanceState = TEXT("SDR");
			else if (dv.available)
			{
				status.luminanceState = dv.sourceRangeFromMetadata ? TEXT("DM") : TEXT("Fallback");
				status.maxCll = FormatHdrLuminance(dv.sourceMin);
				status.maxFall = FormatHdrLuminance(dv.sourceMax);
				if (dv.sceneAvailable)
				{
					status.masteringMin = FormatHdrLuminance(dv.sceneMax);
					status.masteringMax = FormatHdrLuminance(dv.sceneAvg);
				}
			}
		}
	}
	status.rendererName = selected(m_rendererCombo);
	status.rendererState = compactState(text(m_rendererStateText));
	const int selectedRendererIndex = m_rendererCombo.GetCurSel();
	const RendererId* selectedRenderer = selectedRendererIndex >= 0 ?
		reinterpret_cast<const RendererId*>(
			m_rendererCombo.GetItemData(selectedRendererIndex)) : nullptr;
	status.directShowRenderer = selectedRenderer &&
		selectedRenderer->backend == RendererBackend::DIRECTSHOW;
	status.vpRenderer = selectedRenderer &&
		selectedRenderer->backend == RendererBackend::LIBPLACEBO;
	if (status.directShowRenderer)
	{
		const CString prefix(TEXT("DirectShow"));
		if (status.rendererName.Left(prefix.GetLength()).CompareNoCase(prefix) == 0)
		{
			status.rendererName = status.rendererName.Mid(prefix.GetLength());
			status.rendererName.TrimLeft(TEXT(" \t-:|/"));
			if (status.rendererName.IsEmpty())
				status.rendererName = prefix;
		}
	}
	if (m_rendererState == RendererState::RENDERSTATE_RENDERING &&
		m_rendererStartTime != 0)
	{
		const DWORD elapsedMilliseconds = GetTickCount() -
			static_cast<DWORD>(m_rendererStartTime);
		const unsigned long long elapsedSeconds = elapsedMilliseconds / 1000ULL;
		status.rendererUptime.Format(TEXT("%02llu:%02llu:%02llu"),
			elapsedSeconds / 3600ULL, (elapsedSeconds / 60ULL) % 60ULL,
			elapsedSeconds % 60ULL);
	}
	if (status.directShowRenderer)
		status.rendererStartStopMethod =
			selected(m_rendererDirectShowStartStopTimeMethodCombo);
	// Queue getters enforce the renderer lifecycle contract and may only be
	// queried after the graph has reached RENDERING. The Modern view is also
	// refreshed during startup, so keep its initial placeholders until then.
	if (m_videoRenderer &&
		m_rendererState == RendererState::RENDERSTATE_RENDERING)
	{
		const size_t rawQueueSize = m_videoRenderer->GetFrameQueueSize();
		const size_t convertedQueueSize = m_videoRenderer->GetConvertedQueueSize();
		status.queueRaw.Format(TEXT("%zu"), rawQueueSize);
		status.queueConverted.Format(TEXT("%zu"), convertedQueueSize);
		status.queueTotal.Format(TEXT("%zu"),
			rawQueueSize + convertedQueueSize);
		status.queueCapacity.Format(TEXT("%zu"),
			GetRendererVideoFrameQueueSizeMax());

		status.singleQueue = status.vpRenderer;
	}
	status.dropped = text(m_rendererDroppedFrameCountText);
	status.vpLatency = text(m_rendererLatencyToVPText);
	status.ptsLead = text(m_rendererLatencyDsLeadText);
	status.outputLatency = text(m_rendererLatencyToDSText);
	// Read Alpha's presentation timing from the renderer just as the OSD does.
	// The legacy latency statics are only a display cache and can remain at their
	// placeholder values when the Modern view is active.
	if (m_videoRenderer &&
		m_rendererState == RendererState::RENDERSTATE_RENDERING)
	{
		if (status.vpRenderer)
		{
			double presentationLeadMs = 0.0;
			double captureToPresentationMs = 0.0;
			if (m_videoRenderer->GetPresentationTargetTiming(
				presentationLeadMs, captureToPresentationMs))
			{
				status.ptsLead.Format(TEXT("%.01f"), presentationLeadMs);
				status.outputLatency.Format(TEXT("%.01f"),
					captureToPresentationMs);
			}
		}
	}
	status.videoOnly = m_hideUI;
	// The Fullscreen button reflects the operator's request, not completion of
	// the asynchronous renderer transition. This confirms the selection as soon
	// as the toggle is pressed or startup fullscreen is requested.
	status.fullscreenRequested =
		m_rendererFullscreenCheck.GetCheck() == BST_CHECKED;
	m_modernOperatorView.SetStatus(status);
}

LRESULT CVideoProcessorDlg::OnMessageModernOperatorAction(WPARAM wParam, LPARAM)
{
	const auto action = static_cast<ModernOperatorAction>(wParam);
	DebugLog::Log("Modern operator action: id=%u",
		static_cast<unsigned int>(action));
	switch (action)
	{
	case ModernOperatorAction::CaptureRestart:
		OnBnClickedCaptureRestart();
		break;
	case ModernOperatorAction::RendererRestart:
		OnBnClickedRendererRestart();
		break;
	case ModernOperatorAction::QueueReset:
		OnBnClickedRendererReset();
		break;
	case ModernOperatorAction::OpenConfiguration:
		OnCommandConfigEditor();
		break;
	case ModernOperatorAction::ToggleVideoOnly:
		OnCommandToggleNoUi();
		break;
	case ModernOperatorAction::ToggleView:
		OnCommandFullScreenToggle();
		break;
	default:
		return 0;
	}
	RefreshModernStatus();
	return 0;
}


void CVideoProcessorDlg::RestoreFixedDialogLayout()
{
	if (m_hideUI || m_interfaceMode == ApplicationInterface::Mode::Modern ||
		!GetSafeHwnd() || m_fixedControlLayout.empty())
		return;

	HDWP positions = ::BeginDeferWindowPos(
		static_cast<int>(m_fixedControlLayout.size()));
	if (!positions)
		return;

	for (const FixedControlLayout& control : m_fixedControlLayout)
	{
		if (!::IsWindow(control.hwnd))
			continue;

		positions = ::DeferWindowPos(
			positions,
			control.hwnd,
			nullptr,
			control.rect.left,
			control.rect.top,
			control.rect.Width(),
			control.rect.Height(),
			SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER);
		if (!positions)
			return;
	}

	::EndDeferWindowPos(positions);

	// A renderer's combo field can otherwise remain visually stale until clicked.
	m_rendererCombo.RedrawWindow(nullptr, nullptr,
		RDW_ERASE | RDW_FRAME | RDW_INVALIDATE | RDW_UPDATENOW);
}


void CVideoProcessorDlg::RestoreFrameOffsetEditLayout()
{
	if (!m_timingClockFrameOffsetEdit.GetSafeHwnd())
		return;

	for (const FixedControlLayout& control : m_fixedControlLayout)
	{
		if (control.hwnd != m_timingClockFrameOffsetEdit.GetSafeHwnd())
			continue;

		CRect currentRect;
		m_timingClockFrameOffsetEdit.GetWindowRect(&currentRect);
		ScreenToClient(&currentRect);
		if (!currentRect.EqualRect(&control.rect))
		{
			m_timingClockFrameOffsetEdit.SetWindowPos(
				nullptr,
				control.rect.left,
				control.rect.top,
				control.rect.Width(),
				control.rect.Height(),
				SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER);
		}
		return;
	}
}


void CVideoProcessorDlg::OnSize(UINT nType, int cx, int cy)
{
	WindowResizeLayout::HandleSize(cx, cy, [this](int cx, int cy)
		{
			if (m_hideUI)
			{
				if (m_windowedVideoWindow.GetSafeHwnd())
					m_windowedVideoWindow.MoveWindow(0, 0, cx, cy, TRUE);
			}
			else if (m_interfaceMode == ApplicationInterface::Mode::Modern &&
				m_modernOperatorView.GetSafeHwnd())
			{
				ApplyModernLayout();
			}
			else if (m_windowedVideoWindow.GetSafeHwnd() &&
				m_initialClientSize.cx > 0 && m_initialClientSize.cy > 0)
			{
				CRect videoRect = m_initialVideoWindowRect;
				videoRect.right += std::max<LONG>(
					0, static_cast<LONG>(cx) - m_initialClientSize.cx);
				videoRect.bottom += std::max<LONG>(
					0, static_cast<LONG>(cy) - m_initialClientSize.cy);
				m_windowedVideoWindow.MoveWindow(&videoRect, TRUE);
			}
		}, [this]()
		{
			if (m_videoRenderer && !RendererResetOperationInProgress())
			{
				const HWND fullscreenHost = m_fullScreenVideoWindow ?
					m_fullScreenVideoWindow->GetHWND() : nullptr;
				if (WindowResizeLayout::ShouldNotifyOnDialogSize(
					m_activeRendererIsDirectShow, m_rendererTargetHwnd, fullscreenHost))
					m_videoRenderer->OnSize();
			}
			m_rendererTransitionWindow.KeepOnTop();
			m_shaderLoadingWindow.UpdatePosition();
		});

	// Some windowed DirectShow renderers finish processing WM_SIZE after this
	// handler returns.  Restore the fixed UI now and once more after that work
	// completes, without affecting the renderer graph or its media timeline.
	if (!m_hideUI && m_interfaceMode != ApplicationInterface::Mode::Modern)
	{
		RestoreFixedDialogLayout();
		SetTimer(UI_LAYOUT_RESTORE_TIMER_ID, 75, nullptr);
	}

	// Track if this is a significant resize (not just minimize/restore)
	static CSize lastSize(0, 0);
	CSize currentSize(cx, cy);

	bool significantResize = (abs(currentSize.cx - lastSize.cx) > 50 ||
		abs(currentSize.cy - lastSize.cy) > 50) &&
		lastSize.cx > 0 && lastSize.cy > 0;

	// Apply the same ownership rule to graph resets as to OnSize above.
	// Resizing the operator dialog does not resize the separate VP host.
	// Actual host changes arrive via OnMessageFullscreenHostResized.
	const HWND fullscreenHost = m_fullScreenVideoWindow ?
		m_fullScreenVideoWindow->GetHWND() : nullptr;
	if (m_rendererFullscreenCheck.GetCheck() && significantResize && m_videoRenderer &&
		m_rendererState == RendererState::RENDERSTATE_RENDERING &&
		WindowResizeLayout::ShouldNotifyOnDialogSize(
			m_activeRendererIsDirectShow, m_rendererTargetHwnd, fullscreenHost))
	{
		RequestRendererReset(RendererResetReason::Resize, true, 250);
	}

	lastSize = currentSize;
	const bool restoring = m_previewWasMinimized && nType == SIZE_RESTORED;
	m_previewWasMinimized = nType == SIZE_MINIMIZED;
	UpdateEmbeddedPreview(restoring);
	CDialog::OnSize(nType, cx, cy);
}


void CVideoProcessorDlg::OnMove(int x, int y)
{
	CDialog::OnMove(x, y);
	m_shaderLoadingWindow.UpdatePosition();
	UpdateEmbeddedPreview();
}


void CVideoProcessorDlg::OnWindowPosChanged(WINDOWPOS* position)
{
	const bool visibilityChanged = (position->flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW)) != 0;
	CDialog::OnWindowPosChanged(position);
	if (visibilityChanged)
		UpdateEmbeddedPreview();
}


// Preview suspension and renderer changes can start recovery outside the
// sample update below. Log them at the actual transition, once per pause.
static void PauseOsdTrend(CadenceIntervalEstimate& estimate, const char* reason)
{
	const bool before=estimate.RecoveringTrend();
	estimate.PauseRenderer(reason);
	if (!before && estimate.RecoveringTrend()) {
		const auto& last=estimate.LastObservation();
		DebugLog::Log("OSD trend recovery: state=paused retained_s=%.3f source=%llu mode=%u gaps=%llu reason=%s",
			estimate.TrendSeconds(),last.source,static_cast<unsigned>(last.mode),last.counts.gaps,reason);
	}
}

void CVideoProcessorDlg::UpdateEmbeddedPreview(bool restorePlacement)
{
	const HWND preview = m_windowedVideoWindow.GetSafeHwnd();
	if (m_wantToTerminate || !m_videoRenderer ||
		!WindowResizeLayout::IsEmbeddedVpTarget(m_activeRendererIsDirectShow, m_rendererTargetHwnd, preview))
		return;
	// Only the dialog thread measures HWND geometry. Never query the desktop
	// on a capture, conversion or presentation thread.
	if (restorePlacement)
		m_previewRestorePending = true;
	if (m_previewRestorePending && !IsIconic() && ::IsWindowVisible(preview))
	{
		m_previewRestorePending = false; // SetWindowPos can synchronously send WM_MOVE.
		if (WindowResizeLayout::RestorePreview(GetSafeHwnd(), preview))
			DebugLog::Log("VP embedded preview: repositioned lost window on restore");
	}
	const bool suspended = WindowResizeLayout::PreviewSuspended(GetSafeHwnd(), preview);
	if (m_videoRenderer->SetPreviewSuspended(suspended))
	{
		m_osdPlaybackSession.Restart();
		m_videoDelay.Arm(0);
		PauseOsdTrend(m_cadenceIntervalEstimate,"preview_suspension_changed");
	}
}


HCURSOR CVideoProcessorDlg::OnQueryDragIcon()
{
	return static_cast<HCURSOR>(m_hIcon);
}


void CVideoProcessorDlg::OnGetMinMaxInfo(MINMAXINFO* minMaxInfo)
{
	CDialog::OnGetMinMaxInfo(minMaxInfo);

	if (m_hideUI) {
		// Video Only has no control chrome to preserve.  Keep it independently
		// resizable down to the practical 16:9 video minimum, while restoring the
		// larger normal-UI minimum as soon as the controls return.
		CRect minimumWindow(0, 0,
			NoUiLayout::MinimumClientWidth, NoUiLayout::MinimumClientHeight);
		AdjustWindowRectEx(&minimumWindow,
			static_cast<DWORD>(GetWindowLongPtr(GetSafeHwnd(), GWL_STYLE)),
			FALSE,
			static_cast<DWORD>(GetWindowLongPtr(GetSafeHwnd(), GWL_EXSTYLE)));
		minMaxInfo->ptMinTrackSize.x = std::max<LONG>(
			minMaxInfo->ptMinTrackSize.x,
			static_cast<LONG>(minimumWindow.Width()));
		minMaxInfo->ptMinTrackSize.y = std::max<LONG>(
			minMaxInfo->ptMinTrackSize.y,
			static_cast<LONG>(minimumWindow.Height()));
	}
	else {
		// Guarantee minimum size of window
		minMaxInfo->ptMinTrackSize.x = std::max(minMaxInfo->ptMinTrackSize.x, m_minDialogSize.cx);
		minMaxInfo->ptMinTrackSize.y = std::max(minMaxInfo->ptMinTrackSize.y, m_minDialogSize.cy);
	}
}


void CVideoProcessorDlg::OnSetFocus(CWnd* pOldWnd)
{
	CDialog::OnSetFocus(pOldWnd);
}


void CVideoProcessorDlg::OnDisplayChange(UINT bitsPerPixel, int width, int height)
{
	StopFullscreenEdgeWatch();
	m_osdTargetName = {};
	if (m_wantToTerminate)
	{
		DebugLog::Log(
			"Windows display mode change observed during shutdown: "
			"%d x %d, %u bits; recovery scheduling suppressed",
			width, height, bitsPerPixel);
		CDialog::OnDisplayChange(bitsPerPixel, width, height);
		return;
	}

    if (m_fullScreenVideoWindow && m_fullScreenVideoWindow->UsesPhysicalCoordinates() &&
        ::IsWindow(m_fullScreenVideoWindow->GetHWND()))
    {
        DisplayWindowGeometry::PhysicalCoordinates physicalCoordinates;
        MONITORINFO info{sizeof(info)};
        const HWND window = m_fullScreenVideoWindow->GetHWND();
        if (GetMonitorInfoW(SelectFullscreenMonitor(), &info))
        {
            ::SetWindowPos(window, nullptr, info.rcMonitor.left, info.rcMonitor.top,
                info.rcMonitor.right - info.rcMonitor.left, info.rcMonitor.bottom - info.rcMonitor.top,
                SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER);
            RECT client{};
            DisplayWindowGeometry::ClientRect(window, &client);
            DebugLog::Log("Fullscreen display-change physical geometry: monitor=%ldx%ld client=%ldx%ld",
                info.rcMonitor.right - info.rcMonitor.left, info.rcMonitor.bottom - info.rcMonitor.top,
                client.right - client.left, client.bottom - client.top);
        }
    }
	if (g_displayRefreshRateSampler)
		g_displayRefreshRateSampler->ResetMeasurement();

	// A same-mode display reset does not invalidate the OSD estimate. Its
	// contract check will discard history if the monitor or actual rate changes.

	// A display notification is a recovery boundary even when the renderer is
	// not rebuilt.  Give Windows and the HDMI chain the configured settle time,
	// then always re-prime VP's queue so it cannot retain pre-transition frames.
	HWND displayWindow = nullptr;
	if (m_fullScreenVideoWindow && IsWindow(m_fullScreenVideoWindow->GetHWND()))
		displayWindow = m_fullScreenVideoWindow->GetHWND();
	else if (m_windowedVideoWindow.GetSafeHwnd())
		displayWindow = m_windowedVideoWindow.GetSafeHwnd();
	const double previousRefreshRate = m_lastTargetRefreshRateHz;
	const double configuredRefreshRate = GetActiveTargetRefreshRate(displayWindow);
	RefreshUnifiedProfilesForRuleContext("display-refresh-change");
	const bool materiallyDifferentRefreshFamily =
		previousRefreshRate > 0.0 && configuredRefreshRate > 0.0 &&
		std::fabs(previousRefreshRate - configuredRefreshRate) /
			std::max(previousRefreshRate, configuredRefreshRate) >= 0.01;
	if (materiallyDifferentRefreshFamily)
		m_osdPlaybackSession.Restart();
	m_alphaRefreshTransitionPending =
		m_videoRenderer && !m_activeRendererIsDirectShow &&
		materiallyDifferentRefreshFamily;
	if (m_alphaRefreshTransitionPending)
	{
		m_alphaRefreshTransitionPreviousRateHz = previousRefreshRate;
		m_alphaRefreshTransitionCurrentRateHz = configuredRefreshRate;
		DebugLog::Log(
			"Alpha refresh transition requested: previous=%.6fHz configured=%.6fHz "
			"state=timer-pending",
			previousRefreshRate,
			configuredRefreshRate);
	}
	else if (m_videoRenderer && !m_activeRendererIsDirectShow)
	{
		DebugLog::Log(
			"Alpha display change does not require refresh re-prime: previous=%.6fHz "
			"configured=%.6fHz",
			previousRefreshRate,
			configuredRefreshRate);
	}
	m_displayTransitionAwaitingRenderer = true;
	m_queueResetIgnoreEventsUntil = GetTickCount64() + 30000;
	DebugLog::Log(
		"Windows display mode changed: %d x %d, %u bits; "
		"display-rate measurement reset; queue reset scheduled after "
		"configured settle delay",
		width,
		height,
		bitsPerPixel);
	if (m_videoRenderer &&
		m_rendererState == RendererState::RENDERSTATE_RENDERING)
	{
		m_videoRenderer->ResetSubtitlePreviewMode();
		// Treat every confirmed Windows display/HDMI transition as requiring one
		// post-settle queue reset.  The reset coordinator coalesces duplicate
		// notifications and any higher-priority renderer recovery safely.
		RequestRendererReset(RendererResetReason::DisplayTransition, false,
			static_cast<UINT>(m_queueResetDelaySeconds * 1000));
	}
	if (m_videoRenderer &&
		!RendererResetOperationInProgress())
		m_videoRenderer->OnDisplayChange();
	if (m_rendererFullscreenCheck.GetCheck() && m_fullScreenVideoWindow &&
		IsWindow(m_fullScreenVideoWindow->GetHWND()))
	{
		// A renderer-initiated mode switch can leave an already-created popup
		// logically visible and focused but no longer composed above the desktop.
		// Coalesce the display-change burst, then reassert its monitor bounds and
		// z-order after Windows has settled. This also replaces the construction
		// timer when the mode switch takes longer than expected.
		SetTimer(FULLSCREEN_FOCUS_TIMER_ID, 1000, nullptr);
	}
	CDialog::OnDisplayChange(bitsPerPixel, width, height);
	UpdateEmbeddedPreview(true);
}


void CVideoProcessorDlg::OnClose()
{
	DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnClose()")));
	DebugLog::Log(
		"Keyboard close handler: phase=enter want_terminate=%d renderer_state=%d generation=%u retirement_pending=%d reset_active=%d foreground=%p focus=%p",
		m_wantToTerminate ? 1 : 0,
		static_cast<int>(m_rendererState),
		m_rendererGeneration.load(std::memory_order_acquire),
		m_rendererRetirementPending ? 1 : 0,
		RendererResetOperationInProgress() ? 1 : 0,
		reinterpret_cast<void*>(::GetForegroundWindow()),
		reinterpret_cast<void*>(::GetFocus()));

	if (m_wantToTerminate)
	{
		DebugLog::Log(
			"Keyboard close handler: phase=retry result=advance-existing-termination");
		UpdateState();
		return;
	}

	// Set intent first, stopping the discoverer will lead to state update calls
	m_desiredCaptureDevice = nullptr;
	m_wantToTerminate = true;
	m_configurationRpcServer.Stop();
	StopFullscreenEdgeWatch();
	KillTimer(FULLSCREEN_FOCUS_TIMER_ID);
	KillTimer(FULLSCREEN_ACTIVATION_TIMER_ID);
	m_fullscreenActivation.Cancel();
	if (m_fullscreenRetargetPending)
		ClearFullscreenRetarget(false);
	DebugLog::Log(
		"Application shutdown transition activity quiesced: "
		"fullscreen_focus_timer=stopped retarget_pending=0");

	// Stop discovery
	if (m_blackMagicDeviceDiscoverer)
	{
		try
		{
			m_blackMagicDeviceDiscoverer->Stop();
		}
		catch (const std::exception&)
		{
			// Never started because the runtime is absent. Nothing to unwind.
		}
		m_blackMagicDeviceDiscoverer.Release();
	}

	if (m_magewellDeviceDiscoverer)
	{
		try
		{
			m_magewellDeviceDiscoverer->Stop();
		}
		catch (const std::exception&)
		{
			// Never started because the runtime is absent. Nothing to unwind.
		}
		m_magewellDeviceDiscoverer.Release();
	}

	UpdateState();

	// Remove all renderers
	ClearRendererCombo();
	DebugLog::Log("Keyboard close handler: phase=exit result=termination-requested");
}

void CVideoProcessorDlg::CloseOwnedTopLevelWindowsForShutdown()
{
	if (m_statsOverlay)
		m_statsOverlay->Destroy();
	if (m_fullscreenRetargetPending)
		ClearFullscreenRetarget(false);
	if (m_fullScreenVideoWindow)
		FullScreenVideoWindowDestroy();
	m_rendererTransitionWindow.Hide();
	// MFC and USER32 own combo-list, tooltip, and IME helper windows. Destroying
	// every UI-thread top-level here re-enters their lifetime management and can
	// fault in USER32. Only destroy the VP surfaces explicitly owned above.
	DebugLog::Log("Application shutdown owned surface cleanup complete");
}

LRESULT CVideoProcessorDlg::OnUpdateExit(WPARAM, LPARAM)
{
    PostMessage(WM_CLOSE);
    return 1;
}

void CVideoProcessorDlg::OnSysCommand(UINT command, LPARAM lParam)
{
    if ((command & 0xfff0) == UpdateLauncher::MenuCommand)
    { UpdateLauncher::Launch(false, GetSafeHwnd()); return; }
	if ((command & 0xfff0) == CaptureAnalysisDiagnosticsMenuCommand)
	{
		OnCommandCaptureAnalysisDiagnostics(false);
		return;
	}
	if ((command & 0xfff0) == CaptureAnalysisDiagnosticsWithFramesMenuCommand)
	{
		OnCommandCaptureAnalysisDiagnostics(true);
		return;
	}
	if (ApplicationShutdownPolicy::IsCloseSystemCommand(command))
	{
		DebugLog::Log(
			"System close routed: command=0x%04x video_only=%d fullscreen=%d",
			command, m_hideUI ? 1 : 0,
			m_rendererFullscreenCheck.GetCheck() == BST_CHECKED ? 1 : 0);
		OnClose();
		return;
	}
	CDialog::OnSysCommand(command, lParam);
}

void CVideoProcessorDlg::OnTimer(UINT_PTR nIDEvent)
{
	if (nIDEvent == FULLSCREEN_EDGE_TIMER_ID) {
		CheckFullscreenEdge(GetTickCount64());
		return;
	}
    if (nIDEvent == UpdateLauncher::StartupTimer)
    { SetTimer(nIDEvent, 6 * 60 * 60 * 1000, nullptr); UpdateLauncher::Launch(true); return; }
	const ULONGLONG uiNow = GetTickCount64();
	m_lastUiMessageTick.store(uiNow, std::memory_order_release);
	if (nIDEvent == PROFILE_ACTIVATION_TIMER_ID)
	{
		KillTimer(PROFILE_ACTIVATION_TIMER_ID);
		m_profileActivationTimerDueAt = 0;
		DispatchPendingProfileActivations();
		return;
	}
	if (nIDEvent == ANALYSIS_DIAGNOSTIC_STATUS_TIMER_ID)
	{
		if (uiNow < m_analysisDiagnosticCaptionUntilTick)
			return;
		KillTimer(ANALYSIS_DIAGNOSTIC_STATUS_TIMER_ID);
		if (m_analysisDiagnosticCaptionActive)
			SetWindowText(m_analysisDiagnosticCaptionBeforeStatus);
		m_analysisDiagnosticCaptionBeforeStatus.Empty();
		m_analysisDiagnosticCaptionUntilTick = 0;
		m_analysisDiagnosticCaptionActive = false;
		return;
	}
	if (nIDEvent == PROFILE_CHANGE_OVERLAY_TIMER_ID)
	{
		UpdateProfileChangeOverlay(uiNow);
		return;
	}
	if (nIDEvent == ASPECT_OSD_TIMER_ID)
	{
		PollAspectRatioOsd();
		return;
	}
	if (m_configurationEditorPresentationRequired != 0 &&
		m_configurationEditorPresentationAcknowledged !=
			m_configurationEditorPresentationRequired &&
		m_configurationEditorPresentationQueuedTick != 0 &&
		uiNow - m_configurationEditorPresentationQueuedTick >= 1500 &&
		!m_configurationEditorPresentationTimeoutLogged)
	{
		// A dead or blocked Qt process must never make the MFC UI wait. Keep the
		// fullscreen close/shortcut routes independent of this advisory target
		// handoff; a later lifecycle event may safely retry the newest sequence.
		m_configurationEditorPresentationTimeoutLogged = true;
		DebugLog::Log(
			"Configuration editor presentation target acknowledgement timed out: editor=%p target=%p sequence=%u elapsed_ms=%llu state=nonblocking-safe-route-retained",
			reinterpret_cast<void*>(m_configurationEditorPresentationEditor),
			reinterpret_cast<void*>(m_configurationEditorPresentationTarget),
			m_configurationEditorPresentationRequired,
			static_cast<unsigned long long>(
				uiNow - m_configurationEditorPresentationQueuedTick));
	}
	if (m_rendererRetirementPending &&
		TryFinalizeRendererRetirement(
			m_rendererRetirementToken, "ui-timer-reconciliation"))
	{
		UpdateState();
	}
	if (m_rendererResetCoordinator)
	{
		const RendererResetCoordinator::Diagnostics diagnostics =
			m_rendererResetCoordinator->GetDiagnostics();
		if (diagnostics.completionPending)
		{
			CompleteRendererResetOperation();
		}
		const ULONGLONG startedTick =
			m_activeGraphRequestStartedTick.load(std::memory_order_acquire);
		if (diagnostics.operationActive &&
			startedTick != 0 &&
			uiNow - startedTick >= 10000 &&
			m_lastGraphTimeoutLoggedOperationId !=
				diagnostics.activeOperationId)
		{
			m_lastGraphTimeoutLoggedOperationId =
				diagnostics.activeOperationId;
			DebugLog::Log(
				"Reset terminal diagnostic: request=%llu generation=%u "
				"reason=%S scope=%s elapsed=%llums "
				"failure=graph-control-operation-did-not-return; "
				"UI thread remains responsive and overlapping recovery is disabled",
				static_cast<unsigned long long>(
					diagnostics.activeOperationId),
				diagnostics.rendererGeneration,
				ToString(diagnostics.pendingReason),
				ResetScopeName(diagnostics.pendingScope),
				static_cast<unsigned long long>(
					uiNow - startedTick));
			RendererLivenessSnapshot snapshot;
			if (m_videoRenderer &&
				m_videoRenderer->GetLivenessSnapshot(snapshot))
			{
				LogLivenessSnapshot(
					snapshot,
					snapshot.rawQueueDepth,
					snapshot.convertedQueueDepth,
					snapshot.queueCapacity,
					"graph-control-timeout");
			}
		}
	}
	if (m_wantToTerminate)
	{
		// Keep only lifecycle reconciliation alive during shutdown. Timer-driven
		// profile, reset, focus, shader, and display work must not create a new
		// renderer transition after termination intent is published.
		if (m_failedRendererRetirement)
			UpdateState();
		return;
	}

	if (nIDEvent == RENDERER_RESET_MAILBOX_TIMER_ID)
	{
		KillTimer(RENDERER_RESET_MAILBOX_TIMER_ID);
		PumpRendererResetMailbox();
		return;
	}

	if (nIDEvent == QUEUE_PROFILE_RESET_TIMER_ID)
	{
		KillTimer(QUEUE_PROFILE_RESET_TIMER_ID);
		DispatchQueuedQueueProfileReset();
		return;
	}

	if (nIDEvent == TRANSIENT_INVALID_VIDEO_STATE_TIMER_ID)
	{
		KillTimer(TRANSIENT_INVALID_VIDEO_STATE_TIMER_ID);
		if (!m_deferredInvalidCaptureVideoState)
			return;

		const uint64_t remainingMs =
			m_invalidCaptureStateGrace.RemainingMs(GetTickCount64());
		if (remainingMs > 0)
		{
			SetTimer(TRANSIENT_INVALID_VIDEO_STATE_TIMER_ID,
				static_cast<UINT>(remainingMs), nullptr);
			return;
		}

		const uint64_t capturedFrames = m_captureDevice ?
			m_captureDevice->VideoFrameCapturedCount() : 0;
		if (m_invalidCaptureStateGrace.RetainExpiredState(capturedFrames))
		{
			m_deferredInvalidCaptureVideoState.Release();
			m_invalidCaptureStateGrace.Reset();
			DebugLog::Log("Transient invalid capture video state ignored: "
				"mode=legacy capture advanced action=retain-live-renderer");
			return;
		}

		// An advancing frame counter does not prove valid input. Apply the
		// pending invalid state even if no-input callbacks keep arriving.
		m_captureDeviceVideoState = m_deferredInvalidCaptureVideoState;
		m_deferredInvalidCaptureVideoState.Release();
		m_invalidCaptureStateGrace.Reset();
		DebugLog::Log(
			"Transient invalid capture video state persisted through grace; "
			"source=timer action=apply-invalid-state");
		BuildPushVideoState();
		UpdateState();
		return;
	}

	TryRevealRendererTransition(
		m_rendererGeneration.load(std::memory_order_acquire));

	if (nIDEvent == UI_LAYOUT_RESTORE_TIMER_ID)
	{
		KillTimer(UI_LAYOUT_RESTORE_TIMER_ID);
		RestoreFixedDialogLayout();
		return;
	}

	if (nIDEvent == SHADER_SHORTCUT_DEBOUNCE_TIMER_ID)
	{
		KillTimer(SHADER_SHORTCUT_DEBOUNCE_TIMER_ID);
		if (!m_shaderShortcutDebounce.HasPending())
			return;
		if (!m_videoRenderer ||
			m_rendererState != RendererState::RENDERSTATE_RENDERING ||
			m_wantToRestartRenderer)
		{
			SetTimer(SHADER_SHORTCUT_DEBOUNCE_TIMER_ID,
				SHADER_SHORTCUT_DEBOUNCE_MS, nullptr);
			return;
		}

		uint32_t commandId = 0;
		const ULONGLONG now = GetTickCount64();
		if (!m_shaderShortcutDebounce.TryTake(now,
			SHADER_SHORTCUT_DEBOUNCE_MS, commandId))
		{
			const uint32_t remaining =
				m_shaderShortcutDebounce.DelayRemaining(
					now, SHADER_SHORTCUT_DEBOUNCE_MS);
			SetTimer(SHADER_SHORTCUT_DEBOUNCE_TIMER_ID,
				remaining > 0 ? remaining : 1, nullptr);
			return;
		}
		const auto rule = m_shaderShortcutRules.find(
			static_cast<WORD>(commandId));
		DEBUGLOG("Shader shortcut debounce settled selector='%S'",
			rule != m_shaderShortcutRules.end() ?
				static_cast<LPCTSTR>(rule->second) : TEXT("(missing)"));
		ApplyShaderRuleCommand(commandId);
		return;
	}

	if (nIDEvent == SHADER_RULE_REFRESH_TIMER_ID)
	{
		if (m_alphaHostTransitionPending && m_wantToRestartRenderer &&
			m_rendererState == RendererState::RENDERSTATE_RENDERING)
		{
			UpdateState();
		}
        // Preparation is a column in the same profile banner, never a competing popup.
        CString status;
        const bool canReport = m_videoRenderer &&
            (!m_wantToRestartRenderer || m_alphaHostTransitionPending) &&
            (m_rendererState == RendererState::RENDERSTATE_STARTING ||
             m_rendererState == RendererState::RENDERSTATE_READY ||
             m_rendererState == RendererState::RENDERSTATE_RENDERING);
        if (canReport) m_videoRenderer->GetRenderStallStatus(status);
        // Delay the shared status notice, never shader preparation itself.
        // Keep timing across preparation phases, and reset when work finishes.
        constexpr ULONGLONG preparationNoticeDelayMs = 750;
        const ULONGLONG now = GetTickCount64();
        if (status.IsEmpty())
            m_shaderLoadingPendingTick = 0;
        else {
            if (m_shaderLoadingPendingTick == 0)
                m_shaderLoadingPendingTick = now;
            if (now - m_shaderLoadingPendingTick < preparationNoticeDelayMs)
                status.Empty();
        }
        if (status != m_profileShaderStatus) {
            const bool finished = !m_profileShaderStatus.IsEmpty() && status.IsEmpty();
            m_profileShaderStatus = status;

            if (finished && !m_profileChangeOverlayItems.empty()) {
                const auto timing = ProfileChangeOverlay::ResolveTiming(m_profileChangeDisplaySeconds);
                const ULONGLONG visibleFrom = std::max(now, m_profileChangeOverlayShowAfter);
                m_profileChangeOverlayHoldUntil = visibleFrom + timing.holdMilliseconds;
                m_profileChangeOverlayFadeUntil = visibleFrom + timing.totalMilliseconds;
            }
            if (!status.IsEmpty()) SetTimer(PROFILE_CHANGE_OVERLAY_TIMER_ID, 50, nullptr);
            UpdateProfileChangeOverlay(now);
        }
        m_shaderLoadingWindow.Hide();


		if (m_rendererState == RendererState::RENDERSTATE_RENDERING &&
			m_videoRenderer && !m_wantToRestartRenderer)
		{
			CString refreshedShaderRule;
			bool shaderRestartRequired = false;
			if (m_videoRenderer->RefreshShaderRule(
					refreshedShaderRule, shaderRestartRequired))
			{
				PublishActiveProfileStatus();
				PublishProfileChangeOverlay(m_profileRuntime.GetSnapshot(), true);
				if (shaderRestartRequired)
				{
					DEBUGLOG(
						"Conditional shader state changed to '%S'; "
						"restarting renderer for aspect negotiation",
						static_cast<LPCTSTR>(refreshedShaderRule));
					m_postRendererStartRequiresGraph = false;
					m_wantToRestartRenderer = true;
					UpdateState();
				}
			}
		}
		return;
	}

	if (nIDEvent == LLDV_PROFILE_APPLY_TIMER_ID)
	{
		KillTimer(LLDV_PROFILE_APPLY_TIMER_ID);
		if (!m_lldvProfileApplyPending)
			return;
		if (!m_videoRenderer || !m_captureDeviceVideoState ||
			m_rendererState == RendererState::RENDERSTATE_STOPPING ||
			m_rendererState == RendererState::RENDERSTATE_STOPPED ||
			m_rendererState == RendererState::RENDERSTATE_FAILED)
		{
			m_lldvProfileApplyPending = false;
			return;
		}
		if (m_rendererState != RendererState::RENDERSTATE_RENDERING)
		{
			// RenderStart applies the current snapshot before its first state push,
			// but retain this coalesced request until an in-flight graph reaches
			// its running state.
			SetTimer(LLDV_PROFILE_APPLY_TIMER_ID, 25, nullptr);
			return;
		}

		m_lldvProfileApplyPending = false;
		const bool rendererAcceptedState = BuildPushVideoState();
		if (!rendererAcceptedState && m_videoRenderer &&
			m_rendererState == RendererState::RENDERSTATE_RENDERING)
		{
			DebugLog::Log(
				"LLDV profile metadata was rejected by the renderer; restarting graph");
			m_wantToRestartRenderer = true;
			UpdateState();
		}
		return;
	}
	
	// The reset coordinator owns resize debouncing. Keep this timer as a
	// compatibility cleanup path for any stale timer posted before coordination.
	if (nIDEvent == RESIZE_DEBOUNCE_TIMER_ID)
	{
		KillTimer(RESIZE_DEBOUNCE_TIMER_ID);
		return;
	}
	
	if (nIDEvent == FULLSCREEN_ACTIVATION_TIMER_ID)
	{
		KillTimer(FULLSCREEN_ACTIVATION_TIMER_ID);
		const HWND target = m_fullScreenVideoWindow ?
			m_fullScreenVideoWindow->GetHWND() : nullptr;
		const uint32_t generation = m_rendererGeneration.load();
		const bool ready = target && ::IsWindow(target) &&
			m_rendererTargetHwnd == target && m_videoRenderer &&
			m_rendererState == RendererState::RENDERSTATE_RENDERING &&
			m_videoRenderer->HasPresentedLiveFrame() &&
			!m_fullscreenRetargetPending && !m_rendererRetirementPending &&
			!m_wantToRestartRenderer && !m_rendererResetTransitionActive &&
			!m_rendererFirstFrameRevealPendingGeneration &&
			!m_rendererTransitionWindow.IsVisible();
		const auto decision = m_fullscreenActivation.Evaluate(GetTickCount64(),
			m_rendererFullscreenCheck.GetCheck() != FALSE, m_wantToTerminate,
			reinterpret_cast<uintptr_t>(target), generation, ready);
        if (decision == FullscreenActivation::Decision::WaitDelay ||
            decision == FullscreenActivation::Decision::WaitReady)
            ScheduleFullscreenActivation();
		if (decision == FullscreenActivation::Decision::WaitReady)
		{
			// Poll readiness at the retry interval; never target a stale host.
			DebugLog::Log(
				"Fullscreen focus retry: event=await-reveal target=%p generation=%u "
				"ready=%d retarget=%d shield=%d reveal_pending=%u",
				target, generation, ready ? 1 : 0, m_fullscreenRetargetPending ? 1 : 0,
				m_rendererTransitionWindow.IsVisible() ? 1 : 0,
				m_rendererFirstFrameRevealPendingGeneration);
		}
		if (decision != FullscreenActivation::Decision::Activate)
			return;
		const HWND foregroundBefore = ::GetForegroundWindow();
		DWORD foregroundProcess = 0;
		::GetWindowThreadProcessId(foregroundBefore, &foregroundProcess);
		::ShowWindow(target, SW_RESTORE);
		::BringWindowToTop(target);
        BOOL activated = ::SetForegroundWindow(target);
        UINT unlockInputs = 0;
        if (!activated && ::GetForegroundWindow() != target)
        {
            // Windows unlocks foreground activation on ALT input. A background
            // launch (e.g. Explorer retaining foreground) can otherwise deny all
            // ten retries. Keep this fallback inside the bounded entry session,
            // and never combine it with modifiers the user is currently holding.
            bool modifierHeld = false;
            for (const int key : {VK_MENU, VK_CONTROL, VK_SHIFT, VK_LWIN, VK_RWIN})
                modifierHeld = modifierHeld || (::GetAsyncKeyState(key) & 0x8000) != 0;
            if (!modifierHeld)
            {
                INPUT input[2] = {};
                input[0].type = input[1].type = INPUT_KEYBOARD;
                input[0].ki.wVk = input[1].ki.wVk = VK_MENU;
                input[1].ki.dwFlags = KEYEVENTF_KEYUP;
                unlockInputs = ::SendInput(2, input, sizeof(INPUT));
                if (unlockInputs == 1)
                    ::SendInput(1, &input[1], sizeof(INPUT));
                if (unlockInputs == 2)
                    activated = ::SetForegroundWindow(target);
            }
        }
        ::SetActiveWindow(target);
		::SetFocus(target);
		const HWND foregroundAfter = ::GetForegroundWindow();
        const uint64_t attemptTick = GetTickCount64();
		DebugLog::Log(
			"Fullscreen focus retry: event=attempt target=%p generation=%u "
			"requested=%d foreground_before=%p foreground_process=%lu "
			"foreground=%p acquired=%d focus=%p unlock_inputs=%u attempt=%u max_attempts=%u remaining_ms=%llu",
			target, generation, activated ? 1 : 0, foregroundBefore, foregroundProcess,
			foregroundAfter, foregroundAfter == target ? 1 : 0, ::GetFocus(),
            unlockInputs, m_fullscreenActivation.Attempts(), FullscreenActivation::MaximumAttempts,
            static_cast<unsigned long long>(attemptTick < m_fullscreenActivation.Deadline()
                ? m_fullscreenActivation.Deadline() - attemptTick : 0));
        ScheduleFullscreenActivation();
		return;
	}

	// Correct fullscreen placement after the shell/display settles. This
	// display-change timer never takes keyboard focus.
	if (nIDEvent == FULLSCREEN_FOCUS_TIMER_ID)
	{
        DisplayWindowGeometry::PhysicalCoordinates physicalCoordinates(
            m_fullScreenVideoWindow && m_fullScreenVideoWindow->UsesPhysicalCoordinates());
		KillTimer(FULLSCREEN_FOCUS_TIMER_ID);
		HWND configurationEditor = VisibleAssociatedConfigurationEditor();
		if (!configurationEditor)
		{
			configurationEditor = FindConfigurationEditorForCurrentInstallation();
			TrackConfigurationEditor(configurationEditor);
			configurationEditor = VisibleAssociatedConfigurationEditor();
		}
		if (configurationEditor && ::IsWindowVisible(configurationEditor))
		{
			PublishConfigurationEditorPresentationTarget(configurationEditor);
			DebugLog::Log(
				"Fullscreen focus pass skipped while configuration editor is visible: owner_hierarchy=1");
			return;
		}
		if (m_fullScreenVideoWindow && IsWindow(m_fullScreenVideoWindow->GetHWND()))
		{
			DbgLog((LOG_TRACE, 1, TEXT("CVideoProcessorDlg::OnTimer(): FULLSCREEN_FOCUS - Verifying placement")));
			const HWND fullscreenHwnd = m_fullScreenVideoWindow->GetHWND();
			const HWND foregroundBefore = ::GetForegroundWindow();
			DWORD foregroundProcessId = 0;
			if (foregroundBefore)
				::GetWindowThreadProcessId(foregroundBefore,
					&foregroundProcessId);
			const bool mayActivate =
				ConfigurationLiveApply::MayActivateFullscreen(
					GetCurrentProcessId(), foregroundProcessId,
					foregroundBefore != nullptr);
			const HMONITOR requestedMonitor = SelectFullscreenMonitor();
			MONITORINFO monitorInfo = { sizeof(monitorInfo) };
			RECT rectBefore = {};
			::GetWindowRect(fullscreenHwnd, &rectBefore);
			const BOOL visibleBefore = ::IsWindowVisible(fullscreenHwnd);
			const BOOL iconicBefore = ::IsIconic(fullscreenHwnd);
			if (iconicBefore)
				::ShowWindow(fullscreenHwnd,
					mayActivate ? SW_RESTORE : SW_SHOWNOACTIVATE);
			else if (!visibleBefore)
				::ShowWindow(fullscreenHwnd, SW_SHOWNA);

			BOOL placementResult = FALSE;
			if (::GetMonitorInfo(requestedMonitor, &monitorInfo))
			{
				const RECT& targetRect = monitorInfo.rcMonitor;
				placementResult = ::SetWindowPos(
					fullscreenHwnd,
					m_windowedFullScreenMode ? HWND_TOP : HWND_TOPMOST,
					targetRect.left,
					targetRect.top,
					targetRect.right - targetRect.left,
					targetRect.bottom - targetRect.top,
					SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW |
					SWP_FRAMECHANGED);
			}
			const HWND focusBefore = ::GetFocus();
			RECT rectAfter = {};
			::GetWindowRect(fullscreenHwnd, &rectAfter);
			const HMONITOR actualMonitor = ::MonitorFromWindow(
				fullscreenHwnd, MONITOR_DEFAULTTONULL);
			DebugLog::Log(
				"Fullscreen focus timer: target=%p visible_before=%d iconic_before=%d "
				"rect_before=%ld,%ld-%ld,%ld placement=%d requested_monitor=%p "
				"actual_monitor=%p monitor_matched=%d visible_after=%d "
				"rect_after=%ld,%ld-%ld,%ld foreground_before=%p foreground_pid=%lu "
				"activation_allowed=%d focus_before=%p focus_policy=preserve "
				"foreground_after=%p focus_after=%p",
				reinterpret_cast<void*>(fullscreenHwnd),
				visibleBefore ? 1 : 0,
				iconicBefore ? 1 : 0,
				rectBefore.left, rectBefore.top, rectBefore.right, rectBefore.bottom,
				placementResult ? 1 : 0,
				reinterpret_cast<void*>(requestedMonitor),
				reinterpret_cast<void*>(actualMonitor),
				actualMonitor == requestedMonitor ? 1 : 0,
				::IsWindowVisible(fullscreenHwnd) ? 1 : 0,
				rectAfter.left, rectAfter.top, rectAfter.right, rectAfter.bottom,
				reinterpret_cast<void*>(foregroundBefore),
				foregroundProcessId,
				mayActivate ? 1 : 0,
				reinterpret_cast<void*>(focusBefore),
				reinterpret_cast<void*>(::GetForegroundWindow()),
				reinterpret_cast<void*>(::GetFocus()));
		}
		return;
	}

	if (nIDEvent == CONFIGURATION_LIVE_APPLY_TIMER_ID)
	{
		if (m_configurationChangedEvent &&
			WaitForSingleObject(m_configurationChangedEvent, 0) == WAIT_OBJECT_0)
			ApplySavedConfiguration();
		return;
	}

	// The timer only evaluates the shared policy. It never invents a second
	// transition, and it waits behind an in-flight madVR display re-prime.
	if (nIDEvent == EOTF_CHANGE_RESTART_TIMER_ID)
	{
		if (!m_eotfTransition.HasPendingCandidate())
		{
			KillTimer(EOTF_CHANGE_RESTART_TIMER_ID);
			return;
		}

		const bool commitAllowed =
			m_videoRenderer &&
			m_rendererState == RendererState::RENDERSTATE_RENDERING &&
			!RendererResetOperationInProgress() &&
			!m_wantToRestartCapture &&
			!m_wantToRestartRenderer;
		const EotfTransitionResult result =
			m_eotfTransition.Evaluate(GetTickCount64(), commitAllowed);
		if (result.action == EotfTransitionAction::CommitDeferred)
		{
			DebugLog::Log(
				"EOTF transition coalesced: active=%s candidate=%s "
				"observations=%u action=defer-behind-renderer-transition",
				CStringA(ToString(result.active)).GetString(),
				CStringA(ToString(result.candidate)).GetString(),
				result.matchingObservations);
		}
		else if (result.action == EotfTransitionAction::CommitRestart)
		{
			KillTimer(EOTF_CHANGE_RESTART_TIMER_ID);
			DebugLog::Log(
				"EOTF transition committed: active=%s candidate=%s "
				"observations=%u settling_ms=%llu action=restart-renderer",
				CStringA(ToString(result.active)).GetString(),
				CStringA(ToString(result.candidate)).GetString(),
				result.matchingObservations,
				static_cast<unsigned long long>(
					EotfTransitionStabilizer::DefaultSettlingWindowMs));
			m_wantToRestartRenderer = true;
			UpdateState();
		}
		return;
	}

	// DeckLink reports LLDV as BT.2020 + SDR, so the normal raw-EOTF change
	// path cannot see the effective SDR-to-PQ transition.  Once the opt-in
	// heuristic has been stable, rebuild the graph after a short delay; this is
	// the same practical operation as Shift+R, but only for newlldv=true.
	if (nIDEvent == LLDV_CHANGE_RESTART_TIMER_ID)
	{
		if (--m_lldvChangeRestartDelaySeconds <= 0)
		{
			KillTimer(LLDV_CHANGE_RESTART_TIMER_ID);
			m_lldvChangeRestartDelaySeconds = -1;

			if (m_videoRenderer && m_rendererState == RendererState::RENDERSTATE_RENDERING)
			{
				DbgLog((LOG_TRACE, 1, TEXT("New LLDV heuristic: restarting renderer after PQ/HDR metadata stabilization")));
				DebugLog::Log("New LLDV heuristic confirmed: restarting renderer for effective PQ transition");
				m_wantToRestartRenderer = true;
				UpdateState();
			}
		}
		return;
	}

	// Handle regular 1-second timer for UI updates
	if (nIDEvent == TIMER_ID_1SECOND)
	{
		// Recover missed child visibility notifications, including startup
		// before the dialog is first shown. Ordinary moves use WM_MOVE.
		UpdateEmbeddedPreview();
		if (m_failedRendererRetirement)
			UpdateState();
		UpdateActiveOutputSweep(uiNow);

		// A source can publish its BT.2020/SDR state only once at startup.
		// Re-evaluate the opt-in LLDV candidate here so confirmation does not
		// depend on receiving a second video-state notification.
		if (UpdateNewLldvCandidate() && IsNewLldvModeSelected())
		{
			DbgLog((LOG_TRACE, 1, TEXT("New LLDV heuristic confirmed; preparing PQ and synthetic HDR metadata")));

			// Build the effective PQ state now. Dynamic renderers apply it in place;
			// graph-based renderers retain the stabilized delayed-restart behavior
			// when their SDR media type cannot accept the effective PQ transition.
			const bool rendererAcceptedState = BuildPushVideoState();
			if (!m_videoRenderer ||
				!m_videoRenderer->SupportsDynamicVideoState() ||
				!rendererAcceptedState)
			{
				ScheduleNewLldvRendererRestart();
			}
			else
			{
				DebugLog::Log(
					"New LLDV heuristic confirmed: renderer accepted effective PQ transition in place; restart not required");
			}
		}

		CString cstring;

		if (m_rendererState == RendererState::RENDERSTATE_RENDERING)
		{
			// Auto-offset recalculation every 5 seconds (if enabled)
			if (m_timerSeconds % 5 == 0 &&
				m_timingClockFrameOffsetAutoCheck.GetCheck() &&
				m_captureDevice &&
				m_captureDeviceVideoState &&
				m_captureDeviceVideoState->valid)
			{
				int currentOffset = GetTimingClockFrameOffsetMs();
				int autoOffset = CalculateAutoFrameOffset();

				// Only update if offset changed by >= 2ms to avoid jitter
				if (abs(autoOffset - currentOffset) >= 2)
				{
					SetTimingClockFrameOffsetMs(autoOffset);
					UpdateTimingClockFrameOffset();
					DbgLog((LOG_TRACE, 1, TEXT("Auto-offset updated: %dms -> %dms"), currentOffset, autoOffset));
				}
			}

			// The periodic sampler corroborates (or cancels) the same candidate
			// created by capture-state notifications.
			if (m_timerSeconds % 5 == 0 &&
				m_captureDeviceVideoState)
			{
				ObserveEotfTransition(m_captureDeviceVideoState->eotf,
					m_captureDeviceVideoState->valid, "periodic");
			}

			const size_t rawQueueSize = m_videoRenderer->GetFrameQueueSize();
			const size_t convertedQueueSize = m_videoRenderer->GetConvertedQueueSize();
			const size_t currentQueueSize = rawQueueSize + convertedQueueSize;
			
			const uint64_t droppedFrames = m_videoRenderer->DroppedFrameCount();

			const int selectedRenderer = m_rendererCombo.GetCurSel();
			const RendererId* renderer = selectedRenderer >= 0 ?
				reinterpret_cast<const RendererId*>(m_rendererCombo.GetItemData(selectedRenderer)) : nullptr;
			if (renderer && renderer->backend == RendererBackend::LIBPLACEBO)
				cstring.Format(_T("%zu / %zu"), rawQueueSize, GetRendererVideoFrameQueueSizeMax());
			else
				cstring.Format(_T("%zu/%zu/%zu"), rawQueueSize, convertedQueueSize, currentQueueSize);
			m_rendererVideoFrameQueueSizeText.SetWindowText(cstring);

			RendererLatencySnapshot latencySnapshot;
			if (m_videoRenderer->GetLatencySnapshot(latencySnapshot))
			{
				cstring.Format(_T("%.01f"), latencySnapshot.vpInternalMs);
				m_rendererLatencyToVPText.SetWindowText(cstring);
				double alphaPresentationLeadMs = 0.0;
				double alphaCaptureToPresentationMs = 0.0;
				const bool alphaPresentationKnown = renderer &&
					renderer->backend == RendererBackend::LIBPLACEBO &&
					m_videoRenderer->GetPresentationTargetTiming(
						alphaPresentationLeadMs, alphaCaptureToPresentationMs);
				if (alphaPresentationKnown)
				{
					cstring.Format(_T("%.01f"), alphaPresentationLeadMs);
					m_rendererLatencyDsLeadText.SetWindowText(cstring);
					cstring.Format(_T("%.01f"), alphaCaptureToPresentationMs);
					m_rendererLatencyToDSText.SetWindowText(cstring);
				}
				else if (latencySnapshot.scheduledPresentationKnown)
				{
					cstring.Format(_T("%.01f"), latencySnapshot.dsScheduleLeadMs);
					m_rendererLatencyDsLeadText.SetWindowText(cstring);
					cstring.Format(_T("%.01f"), latencySnapshot.scheduledLatencyMs);
					m_rendererLatencyToDSText.SetWindowText(cstring);
				}
				else
				{
					m_rendererLatencyDsLeadText.SetWindowText(_T("---"));
					m_rendererLatencyToDSText.SetWindowText(_T("---"));
				}
			}
			else if (renderer && renderer->backend == RendererBackend::LIBPLACEBO)
			{
				const double alphaInternalMs = std::max(0.0,
					m_videoRenderer->ExitLatencyMs() -
					m_videoRenderer->EntryLatencyMs());
				cstring.Format(_T("%.01f"), alphaInternalMs);
				m_rendererLatencyToVPText.SetWindowText(cstring);
				m_rendererLatencyDsLeadText.SetWindowText(_T("---"));
				m_rendererLatencyToDSText.SetWindowText(_T("---"));
			}
			else
			{
				m_rendererLatencyToVPText.SetWindowText(_T("---"));
				m_rendererLatencyDsLeadText.SetWindowText(_T("---"));
				m_rendererLatencyToDSText.SetWindowText(_T("---"));
			}

			cstring.Format(_T("%lu"), droppedFrames);
			m_rendererDroppedFrameCountText.SetWindowText(cstring);

			// INTELLIGENT QUEUE HEALTH MONITORING
			MonitorQueueHealth(rawQueueSize, convertedQueueSize,
				GetRendererVideoFrameQueueSizeMax(), droppedFrames);
		}
		else
		{
			m_rendererVideoFrameQueueSizeText.SetWindowText(_T(""));
			m_rendererLatencyToVPText.SetWindowText(_T(""));
			m_rendererLatencyDsLeadText.SetWindowText(_T(""));
			m_rendererLatencyToDSText.SetWindowText(_T(""));
			m_rendererDroppedFrameCountText.SetWindowText(TEXT(""));
		}

		if (m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING)
		{
			cstring.Format(_T("%lu"), m_captureDevice->VideoFrameCapturedCount());
			m_inputVideoFrameCountText.SetWindowText(cstring);

			cstring.Format(_T("%lu"), m_captureDevice->VideoFrameMissedCount());
			m_inputVideoFrameMissedText.SetWindowText(cstring);

			// DeckLink hardware-latency measurement was removed from the capture
			// callback. Do not display its zero-initialized storage as a measured
			// end-to-end latency.
			m_inputLatencyMsText.SetWindowText(_T("---"));
		}
		else
		{
			m_inputVideoFrameCountText.SetWindowText(TEXT(""));
			m_inputVideoFrameMissedText.SetWindowText(TEXT(""));
			m_inputLatencyMsText.SetWindowText(_T(""));
		}

		// Prevent screensaver
		if (m_timerSeconds % 60 == 0)
		{
			SetThreadExecutionState(ES_DISPLAY_REQUIRED);
		}

		UpdateStatsOverlay();
		if (m_videoDelay.Pending()) PublishSettledVideoDelay();
		RefreshModernStatus();


		++m_timerSeconds;
	}

	CDialog::OnTimer(nIDEvent);
}

static void LogAspectRatioOsdStateChange(AspectRatioOsd& aspectOsd,
	uint64_t nowMs)
{
	if (!DebugLog::IsEnhancedLoggingEnabled())
		return;
	const auto state = aspectOsd.GetDiagnosticState(nowMs);
	if (!aspectOsd.ShouldLogDiagnostic(state))
		return;
	const CStringA labelRatio(state.displayedLabel.ratio.c_str());
	const CStringA labelName(state.displayedLabel.name.c_str());
	const bool labelHeld =
		state.labelStatus == AspectRatioOsd::LabelStatus::HELD_BUSY ||
		state.labelStatus == AspectRatioOsd::LabelStatus::HELD_UNAVAILABLE ||
		state.labelStatus == AspectRatioOsd::LabelStatus::HELD_AMBIGUOUS;
	DebugLog::Log(
		"VP detected aspect OSD: overlay_requested=1 read_status=%s has_reading=%d last_api_read_available=%d last_api_read_ratio=%.6f last_api_read_ratio_valid=%d detector_source_generation=%llu publication_generation=%llu frame_identity=not-provided osd_label_ratio=%s osd_label_name=%s label_status=%s label_held=%d hold_reason=%s last_api_read_age_ms=%llu label_age_ms=%llu hold_age_ms=%llu",
		AspectRatioOsd::ReadStatusName(state.readStatus),
		state.hasReading ? 1 : 0,
		state.hasReading && state.lastReading.available ? 1 : 0,
		state.hasReading ? state.lastReading.ratio : 0.0,
		state.rawRatioValid ? 1 : 0,
		static_cast<unsigned long long>(state.lastReading.sourceGeneration),
		static_cast<unsigned long long>(state.lastReading.publicationGeneration),
		labelRatio.GetString(), labelName.GetString(),
		AspectRatioOsd::LabelStatusName(state.labelStatus), labelHeld ? 1 : 0,
		AspectRatioOsd::HoldReasonName(state.labelStatus),
		static_cast<unsigned long long>(state.lastReadAgeMs),
		static_cast<unsigned long long>(state.labelAgeMs),
		static_cast<unsigned long long>(state.holdAgeMs));
}

void CVideoProcessorDlg::PollAspectRatioOsd()
{
	if (!m_statsOverlayRequestedVisible || !m_statsOverlay || !m_lastStatsData ||
		!m_videoRenderer || !m_videoRenderer->SupportsNativeStatsOverlay() ||
		m_rendererState != RendererState::RENDERSTATE_RENDERING ||
		m_lastStatsTelemetryRenderer != m_videoRenderer.get() ||
		m_lastStatsTelemetryGeneration != m_transitionGeneration ||
		!m_lastStatsData->isAlphaRenderer)
		return;

	DetectedPictureAspect detected;
	if (!m_videoRenderer->GetDetectedPictureAspect(detected))
	{
		const uint64_t nowMs = GetTickCount64();
		m_aspectRatioOsd.MarkReadBusy(nowMs);
		LogAspectRatioOsdStateChange(m_aspectRatioOsd, nowMs);
		return;
	}
	const uint64_t nowMs = GetTickCount64();
	const auto& label = m_aspectRatioOsd.Update(detected, nowMs);
	LogAspectRatioOsdStateChange(m_aspectRatioOsd, nowMs);
	if (m_lastStatsData->aspectRatio == label.ratio.c_str() &&
		m_lastStatsData->aspectName == label.name.c_str())
		return;

	m_lastStatsData->aspectRatio = label.ratio.c_str();
	m_lastStatsData->aspectName = label.name.c_str();
	m_statsOverlay->UpdateAspectRatio(m_lastStatsData->aspectRatio, m_lastStatsData->aspectName);
	std::vector<uint8_t> pixels;
	int width = 0;
	int height = 0;
	int stride = 0;
	if (m_statsOverlay->RenderBgra(pixels, width, height, stride))
		m_videoRenderer->SetNativeStatsOverlay(
			pixels.data(), pixels.size(), width, height, stride);
}

namespace
{
	// Inspect the windows above the already-topmost fullscreen host. Abort
	// on real overlap, including an open taskbar, dialog or profile editor.
	struct FullscreenStack
	{
		HWND host;
		RECT output;
		POINT cursor;
		DWORD shellPid;
		HWND edge = nullptr;
		bool reachedHost = false;

		static BOOL CALLBACK Visit(HWND window, LPARAM param)
		{
			auto& stack = *reinterpret_cast<FullscreenStack*>(param);
			if (window == stack.host)
			{
				stack.reachedHost = true;
				return FALSE;
			}
			if (!IsWindowVisible(window) || IsIconic(window)) return TRUE;
			RECT bounds{}, overlap{};
			if (!GetWindowRect(window, &bounds)) return FALSE;
			if (!IntersectRect(&overlap, &stack.output, &bounds)) return TRUE;
			DWORD cloaked = 0;
			if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
				cloaked) return TRUE;
			RECT drawn{};
			if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS,
				&drawn, sizeof(drawn))) && !IntersectRect(&overlap, &stack.output, &drawn))
				return TRUE; // invisible resize border from an adjacent monitor
			DWORD pid = 0;
			GetWindowThreadProcessId(window, &pid);
			wchar_t name[64]{};
			if (pid != stack.shellPid || !GetClassNameW(window, name, _countof(name)) ||
				!FullscreenEdgeWatch::TaskbarClass(name) ||
				!FullscreenFlipRecovery::RetractedEdge(stack.output, bounds, stack.cursor))
				return FALSE;
			stack.edge = window;
			return TRUE;
		}
	};

	// Cache the shell handle off the hot path. A retracted tray can extend
	// almost entirely offscreen, so match the actual lip, not its centre.
	HWND FindPlaybackTaskbar(HMONITOR monitor)
	{
		DisplayWindowGeometry::PhysicalCoordinates physical;
		MONITORINFO info{sizeof(info)};
		if (!GetMonitorInfo(monitor, &info)) return nullptr;
		const wchar_t* name = (info.dwFlags & MONITORINFOF_PRIMARY) ?
			L"Shell_TrayWnd" : L"Shell_SecondaryTrayWnd";
		HWND bar = nullptr;
		while ((bar = ::FindWindowExW(nullptr, bar, name, nullptr)) != nullptr) {
			// Stay subscribed while the tray is expanded or under the mouse.
			// Revalidate the actual lip and cursor before any intervention.
			RECT rect{}, overlap{};
			if (GetWindowRect(bar, &rect) && IntersectRect(&overlap, &info.rcMonitor, &rect) &&
				((overlap.left == info.rcMonitor.left && overlap.right == info.rcMonitor.right) ||
				 (overlap.top == info.rcMonitor.top && overlap.bottom == info.rcMonitor.bottom)))
				return bar;
		}
		return nullptr;
	}

	void RecoverFullscreenStack(HWND host, HMONITOR monitor, FullscreenFlipRecovery& recovery,
		ULONGLONG now, FullscreenEdgeWatch* watch = nullptr, bool fromShell = false)
	{
		DisplayWindowGeometry::PhysicalCoordinates physical;
		MONITORINFO info{sizeof(info)};
		RECT bounds{};
		POINT cursor{};
		DWORD shellPid = 0;
		const HWND shell = GetShellWindow();
		if (!shell || !GetWindowThreadProcessId(shell, &shellPid) ||
			!IsWindowVisible(host) || IsIconic(host) ||
			!(GetWindowLongPtrW(host, GWL_EXSTYLE) & WS_EX_TOPMOST) ||
			MonitorFromWindow(host, MONITOR_DEFAULTTONULL) != monitor ||
			!GetMonitorInfo(monitor, &info) || !GetWindowRect(host, &bounds) ||
			!EqualRect(&bounds, &info.rcMonitor) || !GetCursorPos(&cursor))
			return;
		RECT tray{};
		if (watch && (!IsWindowVisible(watch->Taskbar()) ||
			!GetWindowRect(watch->Taskbar(), &tray) ||
			!FullscreenFlipRecovery::RetractedEdge(info.rcMonitor, tray, cursor)))
			return;
		FullscreenStack stack{host, bounds, cursor, shellPid};
		EnumWindows(FullscreenStack::Visit, reinterpret_cast<LPARAM>(&stack));
		if (!stack.reachedHost || !stack.edge || (watch && watch->Taskbar() != stack.edge) ||
			GetForegroundWindow() == stack.edge ||
			!GetWindowRect(stack.edge, &bounds) || !GetCursorPos(&cursor) ||
			!FullscreenFlipRecovery::RetractedEdge(info.rcMonitor, bounds, cursor))
			return;

		if (watch) watch->Attempted(now);
		else recovery.Attempted(now);
		const BOOL raised = SetWindowPos(host, HWND_TOPMOST, 0, 0, 0, 0,
			SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
		DebugLog::Log(watch ?
			"VP fullscreen edge intervention: retracted taskbar=%p host=%p raised=%d error=%lu shell_event=%d" :
			"VP fullscreen flip recovery: retracted taskbar=%p host=%p raised=%d error=%lu",
			reinterpret_cast<void*>(stack.edge), reinterpret_cast<void*>(host),
			raised ? 1 : 0, raised ? 0UL : GetLastError(), fromShell ? 1 : 0);
	}
}

namespace
{
	// Out-of-context callbacks run on the installing UI thread. Post to
	// the dialog so no window move or renderer access occurs in a callback.
	struct ShellReorderWatch
	{
		HWINEVENTHOOK hook = nullptr, location = nullptr;
		HWND dialog = nullptr, desktop = nullptr, primary = nullptr, tray = nullptr;
		FullscreenEdgeWatch::ReorderNotice notice;
	};
	thread_local ShellReorderWatch shellOrder;

	void CALLBACK OnShellOrder(HWINEVENTHOOK hook, DWORD event, HWND window, LONG object,
		LONG child, DWORD, DWORD)
	{
		if (!hook || (hook != shellOrder.hook && hook != shellOrder.location)) return;
		// Both subscriptions share a single pending check per watch.
		const auto token = shellOrder.hook;
		if (shellOrder.notice.Queue(token, hook == shellOrder.location ? token : hook, shellOrder.desktop,
			window, object, child, event, shellOrder.primary, shellOrder.tray) &&
			!::PostMessageW(shellOrder.dialog, WM_MESSAGE_FULLSCREEN_SHELL_REORDER,
				reinterpret_cast<WPARAM>(token), 0))
			shellOrder.notice.Consume(token);
	}

	bool WatchShellOrder(HWND dialog, HWND bar)
	{
		DWORD pid = 0, barPid = 0;
		const HWND shell = GetShellWindow();
		if (!shell || !GetWindowThreadProcessId(shell, &pid) || !pid ||
			!GetWindowThreadProcessId(bar, &barPid) || barPid != pid) return false;
		shellOrder.dialog = dialog;
		shellOrder.desktop = GetDesktopWindow();
		shellOrder.primary = ::FindWindowW(L"Shell_TrayWnd", nullptr);
		shellOrder.tray = bar;
		shellOrder.hook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_REORDER,
			nullptr, OnShellOrder, pid, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
		DWORD thread = GetWindowThreadProcessId(bar, nullptr);
		if (shellOrder.hook && thread)
			shellOrder.location = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE,
				nullptr, OnShellOrder, pid, thread, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
		return shellOrder.hook != nullptr;
	}
}

LRESULT CVideoProcessorDlg::OnFullscreenShellReorder(WPARAM hook, LPARAM)
{
	if (shellOrder.dialog == GetSafeHwnd() &&
		shellOrder.notice.Consume(reinterpret_cast<HWINEVENTHOOK>(hook)))
		CheckFullscreenEdge(GetTickCount64(), true);
	return 0;
}

void CVideoProcessorDlg::StopFullscreenEdgeWatch()
{
	if (!m_fullscreenEdgeWatch.Host()) return;
	const auto hook = shellOrder.hook;
	const auto location = shellOrder.location;
	shellOrder = {};
	if (location) UnhookWinEvent(location);
	if (hook) UnhookWinEvent(hook);
	KillTimer(FULLSCREEN_EDGE_TIMER_ID);
	m_fullscreenEdgeWatch = {};
}

void CVideoProcessorDlg::CheckFullscreenEdge(ULONGLONG now, bool fromShell)
{
	const HWND host = m_fullscreenEdgeWatch.Host();
	if (!m_fullscreenEdgeWatch.Active(now) || !m_fullscreenFlipRecovery.Preferred() ||
		m_wantToTerminate || m_wantToRestartRenderer || m_wantToRestartCapture ||
		m_activeRendererIsDirectShow || m_windowedFullScreenMode || m_fullscreenRetargetPending ||
		!m_fullScreenVideoWindow || host != m_fullScreenVideoWindow->GetHWND() ||
		m_rendererTargetHwnd != host || m_rendererState != RendererState::RENDERSTATE_RENDERING ||
		m_captureDeviceState != CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING ||
		m_cadenceInputLocked == InputLocked::NO || !m_captureDeviceVideoState ||
		!m_captureDeviceVideoState->valid) {
		StopFullscreenEdgeWatch();
		return;
	}
	if (m_fullscreenEdgeWatch.Inspect(host, now,
			[](HWND window) { return ::GetWindow(window, GW_HWNDPREV); })) {
		RecoverFullscreenStack(host, m_fullscreenEdgeWatch.Monitor(), m_fullscreenFlipRecovery,
			now, &m_fullscreenEdgeWatch, fromShell);
	}
}

void CVideoProcessorDlg::UpdateStatsOverlay(bool resetCounters)
{
	HWND displayWindow = nullptr;
	if (m_fullScreenVideoWindow && IsWindow(m_fullScreenVideoWindow->GetHWND()))
		displayWindow = m_fullScreenVideoWindow->GetHWND();
	else if (m_windowedVideoWindow.GetSafeHwnd())
		displayWindow = m_windowedVideoWindow.GetSafeHwnd();
	// Keep the fallback vblank sampler associated with the active render window
	// even when DWM timing is available. Scene Detect uses the sampler's phase
	// only while enabled; otherwise it remains on its low-overhead cadence.
	g_displayRefreshRateSampler->SetWindow(displayWindow);
	const double activeTargetRefreshRate =
		GetActiveTargetRefreshRate(displayWindow, &m_osdTargetName);
	if (m_videoRenderer && activeTargetRefreshRate > 0.0)
		m_lastTargetRefreshRateHz = activeTargetRefreshRate;
	// Seed interval compensation from the configured path family. The selected
	// value still comes only from measured DXGI samples after validation.
	g_displayRefreshRateSampler->SetNominalRate(activeTargetRefreshRate);
	g_displayRefreshRateSampler->SetPhaseTracking(m_sceneAwareTimingCorrection);
	// DWM provides a useful current phase, but qpcRefreshPeriod is effectively
	// the nominal compositor period rather than the measured physical display
	// rate. Scene correction must only use a recent physical-vblank average.
	DisplayTimingSnapshot displayTiming = GetDisplayTimingSnapshot(displayWindow);
	const DisplayTimingSnapshot sampledDisplayTiming =
		g_displayRefreshRateSampler->GetTimingSnapshot();
	LARGE_INTEGER qpcNow = {};
	QueryPerformanceCounter(&qpcNow);
	const bool sampledRateIsFresh =
		sampledDisplayTiming.refreshRateHz > 0.0 &&
		sampledDisplayTiming.qpcFrequency > 0 &&
		sampledDisplayTiming.rateMeasuredQpc > 0 &&
		qpcNow.QuadPart >= sampledDisplayTiming.rateMeasuredQpc &&
		(qpcNow.QuadPart - sampledDisplayTiming.rateMeasuredQpc) <=
			sampledDisplayTiming.qpcFrequency * 20;
	const bool startupRateIsFresh =
		sampledDisplayTiming.startupRefreshRateHz > 0.0 &&
		sampledDisplayTiming.qpcFrequency > 0 &&
		sampledDisplayTiming.startupRateMeasuredQpc > 0 &&
		qpcNow.QuadPart >= sampledDisplayTiming.startupRateMeasuredQpc &&
		(qpcNow.QuadPart - sampledDisplayTiming.startupRateMeasuredQpc) <=
			sampledDisplayTiming.qpcFrequency * 5;
	const double rawWaitMinimumMs =
		sampledDisplayTiming.qpcFrequency > 0 &&
		sampledDisplayTiming.minimumWaitIntervalQpc > 0 ?
		static_cast<double>(sampledDisplayTiming.minimumWaitIntervalQpc) * 1000.0 /
			static_cast<double>(sampledDisplayTiming.qpcFrequency) : 0.0;
	const double rawWaitMaximumMs =
		sampledDisplayTiming.qpcFrequency > 0 &&
		sampledDisplayTiming.maximumWaitIntervalQpc > 0 ?
		static_cast<double>(sampledDisplayTiming.maximumWaitIntervalQpc) * 1000.0 /
			static_cast<double>(sampledDisplayTiming.qpcFrequency) : 0.0;
	const double startupRawWaitMinimumMs =
		sampledDisplayTiming.qpcFrequency > 0 &&
		sampledDisplayTiming.startupMinimumWaitIntervalQpc > 0 ?
		static_cast<double>(sampledDisplayTiming.startupMinimumWaitIntervalQpc) *
			1000.0 / static_cast<double>(sampledDisplayTiming.qpcFrequency) : 0.0;
	const double startupRawWaitMaximumMs =
		sampledDisplayTiming.qpcFrequency > 0 &&
		sampledDisplayTiming.startupMaximumWaitIntervalQpc > 0 ?
		static_cast<double>(sampledDisplayTiming.startupMaximumWaitIntervalQpc) *
			1000.0 / static_cast<double>(sampledDisplayTiming.qpcFrequency) : 0.0;
	// Keep current readiness and phase-sensitive cadence validation separate.
	// The former needs a clean, recent rate promptly; the latter intentionally
	// waits for the longer weighted-history predicate.
	DisplayRefreshRateInput displayRateInput;
	displayRateInput.candidateRateHz = sampledDisplayTiming.refreshRateHz;
	displayRateInput.rawWaitRateHz = sampledDisplayTiming.rawWaitRateHz;
	displayRateInput.nominalRateHz = activeTargetRefreshRate;
	displayRateInput.minimumWaitIntervalMs = rawWaitMinimumMs;
	displayRateInput.maximumWaitIntervalMs = rawWaitMaximumMs;
	displayRateInput.compensatedIntervals =
		sampledDisplayTiming.intervalsObserved;
	displayRateInput.rawWaitIntervals =
		sampledDisplayTiming.rawWaitIntervalsObserved;
	displayRateInput.fresh = sampledRateIsFresh;
	displayRateInput.stable = sampledDisplayTiming.rateStable;
	const DisplayRefreshRateResult displayRateResult =
		EvaluateDisplayRefreshRate(displayRateInput);
	DisplayRefreshRateInput readinessRateInput = displayRateInput;
	readinessRateInput.candidateRateHz =
		sampledDisplayTiming.readinessRefreshRateHz;
	readinessRateInput.readinessObservationSeconds =
		sampledDisplayTiming.readinessEvidenceSeconds;
	// Output readiness uses the policy's short evidence rule. It must not
	// borrow the phase predicate, which deliberately requires a longer run.
	readinessRateInput.stable = false;
	const DisplayRefreshRateResult readinessRateResult =
		EvaluateDisplayRefreshRate(readinessRateInput);
	// Startup evidence uses the first credible two seconds of DXGI vblank
	// intervals. It is separately cadence- and nominal-validated, rather than
	// borrowing samples from the post-transition quarantine or phase history.
	DisplayRefreshRateInput startupRateInput;
	startupRateInput.candidateRateHz =
		sampledDisplayTiming.startupRefreshRateHz;
	startupRateInput.rawWaitRateHz =
		sampledDisplayTiming.startupRawWaitRateHz;
	startupRateInput.nominalRateHz = activeTargetRefreshRate;
	startupRateInput.minimumWaitIntervalMs = startupRawWaitMinimumMs;
	startupRateInput.maximumWaitIntervalMs = startupRawWaitMaximumMs;
	startupRateInput.compensatedIntervals =
		sampledDisplayTiming.startupIntervalsObserved;
	startupRateInput.rawWaitIntervals =
		sampledDisplayTiming.startupRawWaitIntervalsObserved;
	startupRateInput.startupObservationSeconds =
		sampledDisplayTiming.startupEvidenceSeconds;
	startupRateInput.fresh = startupRateIsFresh;
	startupRateInput.stable = false;
	const DisplayRefreshRateResult startupRateResult =
		EvaluateDisplayRefreshRate(startupRateInput);
	const double measuredDisplayRefreshRate =
		displayRateResult.selectedRateHz;
	const double nominalInputRefreshRate =
		m_captureDeviceVideoState && m_captureDeviceVideoState->valid &&
		m_captureDeviceVideoState->displayMode ?
			m_captureDeviceVideoState->displayMode->RefreshRateHz() : 0.0;
	double configuredDisplayRefreshRate = 0.0;
	int matchedOverrideNominalRate = 0;
	const bool displayRefreshRateOverridden = nominalInputRefreshRate > 0.0 &&
		TryGetDisplayRefreshRateOverride(nominalInputRefreshRate,
			configuredDisplayRefreshRate, matchedOverrideNominalRate);
	double madVRDetectedRefreshRate = 0.0;
	const bool madVRDetectedRefreshRateKnown =
		m_rendererState == RendererState::RENDERSTATE_RENDERING &&
		m_videoRenderer && m_videoRenderer->GetDetectedDisplayRefreshRate(
			madVRDetectedRefreshRate);
	// An explicit configuration remains authoritative. Otherwise, madVR's own
	// settled display measurement is preferred for its graph. DXGI remains the
	// immediate source during HDMI/renderer warm-up and the fallback for Alpha.
	const double displayRefreshRate = displayRefreshRateOverridden ?
		configuredDisplayRefreshRate :
		(madVRDetectedRefreshRateKnown ? madVRDetectedRefreshRate :
			measuredDisplayRefreshRate);
	// Keep the renderer informed of the monitor-qualified display rate.
	// Its GPU capacity budget is separately based on the source/render cadence.
	if (m_videoRenderer)
	{
		m_videoRenderer->SetRenderLoadDisplayRefreshRate(
			displayRefreshRate >= 10.0 ? displayRefreshRate :
			activeTargetRefreshRate);
	}
	const std::wstring monitorDeviceName = GetMonitorDeviceName(displayWindow);
	const double dxgiTargetMismatchPpm =
		sampledDisplayTiming.refreshRateHz > 0.0 &&
		activeTargetRefreshRate > 0.0 ?
			(sampledDisplayTiming.refreshRateHz /
				activeTargetRefreshRate - 1.0) * 1000000.0 : 0.0;

	// A large mismatch can poison the cumulative estimator indefinitely. Start
	// a bounded number of fresh generations for the same display contract so a
	// newer credible measurement can replace it without creating a reset loop.
	static std::wstring recoveryMonitorDeviceName;
	static double recoveryTargetRate = 0.0;
	static unsigned int recoveryAttempts = 0;
	static ULONGLONG lastRecoveryTick = 0;
	const ULONGLONG displayTimingLogTick = GetTickCount64();
	const bool recoveryContractChanged =
		recoveryMonitorDeviceName != monitorDeviceName ||
		std::fabs(recoveryTargetRate - activeTargetRefreshRate) >= 0.01;
	if (recoveryContractChanged)
	{
		recoveryMonitorDeviceName = monitorDeviceName;
		recoveryTargetRate = activeTargetRefreshRate;
		recoveryAttempts = 0;
		lastRecoveryTick = 0;
	}
	if (displayRateResult.decision == DisplayRefreshRateDecision::Accepted)
		recoveryAttempts = 0;
	bool recoveryRequested = false;
	if (displayRateResult.shouldRecalculate && recoveryAttempts < 2 &&
		(lastRecoveryTick == 0 ||
			displayTimingLogTick - lastRecoveryTick >= 5000))
	{
		g_displayRefreshRateSampler->ResetMeasurement();
		++recoveryAttempts;
		lastRecoveryTick = displayTimingLogTick;
		recoveryRequested = true;
	}

	// Log material rate decisions and a bounded periodic warm-up record. DXGI
	// remains the measured source; DWM and the target path are cross-checks.
	static double lastLoggedCandidateRate = 0.0;
	static double lastLoggedDwmPeriodRate = 0.0;
	static double lastLoggedDwmAdvertisedRate = 0.0;
	static double lastLoggedTargetRate = 0.0;
	static double lastLoggedSelectedRate = 0.0;
	static DisplayRefreshRateDecision lastLoggedDecision =
		DisplayRefreshRateDecision::Unavailable;
	static DisplayRefreshRateReason lastLoggedReason =
		DisplayRefreshRateReason::NoSamples;
	static uint64_t lastLoggedGeneration = 0;
	static bool lastLoggedOverrideActive = false;
	static ULONGLONG lastDisplayTimingLogTick = 0;
	static double lastAcceptedMeasuredRate = 0.0;
	static uint64_t lastAcceptedGeneration = 0;
	static ULONGLONG lastAcceptedTick = 0;
	const auto rateChanged = [](double previous, double current) {
		return (previous <= 0.0) != (current <= 0.0) ||
			(previous > 0.0 && current > 0.0 &&
				fabs(previous - current) / previous >= 0.0001);
	};
	if (sampledDisplayTiming.refreshRateHz > 0.0 ||
		displayRefreshRateOverridden ||
		displayTiming.refreshRateHz > 0.0 ||
		activeTargetRefreshRate > 0.0)
	{
		const ULONGLONG periodicLogInterval =
			displayRateResult.decision == DisplayRefreshRateDecision::Accepted ?
			30000 : 5000;
		const bool shouldLogDisplayTiming = lastDisplayTimingLogTick == 0 ||
			displayTimingLogTick - lastDisplayTimingLogTick >=
				periodicLogInterval ||
			rateChanged(lastLoggedCandidateRate,
				sampledDisplayTiming.refreshRateHz) ||
			rateChanged(lastLoggedDwmPeriodRate, displayTiming.refreshRateHz) ||
			rateChanged(lastLoggedDwmAdvertisedRate,
				displayTiming.advertisedRefreshRateHz) ||
			rateChanged(lastLoggedTargetRate, activeTargetRefreshRate) ||
			rateChanged(lastLoggedSelectedRate, displayRefreshRate) ||
			lastLoggedDecision != displayRateResult.decision ||
			lastLoggedReason != displayRateResult.reason ||
			lastLoggedGeneration != sampledDisplayTiming.generation ||
			recoveryRequested ||
			lastLoggedOverrideActive != displayRefreshRateOverridden;
		if (shouldLogDisplayTiming)
		{
			std::ostringstream selectedRateText;
			const char* selectedSource = "measured unavailable";
			if (displayRefreshRateOverridden)
			{
				selectedRateText << std::fixed << std::setprecision(6)
					<< configuredDisplayRefreshRate << " Hz";
				selectedSource = "CONFIG OVERRIDE";
			}
			else if (madVRDetectedRefreshRateKnown)
			{
				selectedRateText << std::fixed << std::setprecision(6)
					<< madVRDetectedRefreshRate << " Hz";
				selectedSource = "madVR detected refresh";
			}
			else if (measuredDisplayRefreshRate > 0.0)
			{
				selectedRateText << std::fixed << std::setprecision(6)
					<< measuredDisplayRefreshRate << " Hz";
				selectedSource = "measured DXGI";
			}
			else
			{
				selectedRateText << "---";
			}
			const double candidateAgeSeconds =
				sampledDisplayTiming.qpcFrequency > 0 &&
				sampledDisplayTiming.rateMeasuredQpc > 0 &&
				qpcNow.QuadPart >= sampledDisplayTiming.rateMeasuredQpc ?
				static_cast<double>(qpcNow.QuadPart -
					sampledDisplayTiming.rateMeasuredQpc) /
					static_cast<double>(sampledDisplayTiming.qpcFrequency) :
				0.0;
			const double previousSelectedAgeSeconds =
				lastAcceptedTick > 0 &&
				displayTimingLogTick >= lastAcceptedTick ?
				static_cast<double>(displayTimingLogTick -
					lastAcceptedTick) / 1000.0 : 0.0;
			const char* preventedConsumers =
				displayRefreshRateOverridden || madVRDetectedRefreshRateKnown ||
				displayRateResult.decision ==
					DisplayRefreshRateDecision::Accepted ?
				"none" : "OSD,scene-aware,PPM/delivery";
			DebugLog::Log(
				"Display timing sources: monitor=%ls; DXGI WaitForVBlank=%.6f Hz "
					"(fresh=%d stable=%d compensated=%llu raw=%.6f Hz rawCount=%llu "
					"rawGap=%.3f..%.3fms); DWM period=%.6f Hz advertised=%.6f Hz "
					"composition=%d result=0x%08lX; Windows target path=%.6f Hz; "
					"DXGI-target=%+.1f ppm; generation=%llu candidateAge=%.1fs; "
					"previous=%.6f Hz generation=%llu age=%.1fs; "
					"decision=%s reason=\"%s\" recalculate=%d attempt=%u/2; "
					"selected=%s (%s%s); prevented=%s",
				monitorDeviceName.c_str(),
				sampledDisplayTiming.refreshRateHz,
				sampledRateIsFresh ? 1 : 0,
				sampledDisplayTiming.rateStable ? 1 : 0,
				static_cast<unsigned long long>(sampledDisplayTiming.intervalsObserved),
				sampledDisplayTiming.rawWaitRateHz,
				static_cast<unsigned long long>(sampledDisplayTiming.rawWaitIntervalsObserved),
				rawWaitMinimumMs, rawWaitMaximumMs,
				displayTiming.refreshRateHz,
				displayTiming.advertisedRefreshRateHz,
				displayTiming.dwmCompositionEnabled ? 1 : 0,
				static_cast<unsigned long>(displayTiming.dwmTimingResult),
				activeTargetRefreshRate,
				dxgiTargetMismatchPpm,
				static_cast<unsigned long long>(
					sampledDisplayTiming.generation),
				candidateAgeSeconds,
				lastAcceptedMeasuredRate,
				static_cast<unsigned long long>(lastAcceptedGeneration),
				previousSelectedAgeSeconds,
				ToString(displayRateResult.decision),
				ToString(displayRateResult.reason),
				recoveryRequested ? 1 : 0,
				recoveryAttempts,
				selectedRateText.str().c_str(),
				selectedSource,
				displayRefreshRateOverridden ?
					(std::string(" nominal=") +
						std::to_string(matchedOverrideNominalRate)).c_str() :
					"",
				preventedConsumers);
			lastLoggedCandidateRate =
				sampledDisplayTiming.refreshRateHz;
			lastLoggedDwmPeriodRate = displayTiming.refreshRateHz;
			lastLoggedDwmAdvertisedRate = displayTiming.advertisedRefreshRateHz;
			lastLoggedTargetRate = activeTargetRefreshRate;
			lastLoggedSelectedRate = displayRefreshRate;
			lastLoggedDecision = displayRateResult.decision;
			lastLoggedReason = displayRateResult.reason;
			lastLoggedGeneration = sampledDisplayTiming.generation;
			lastLoggedOverrideActive = displayRefreshRateOverridden;
			lastDisplayTimingLogTick = displayTimingLogTick;
		}
	}
	if (displayRateResult.decision == DisplayRefreshRateDecision::Accepted &&
		(lastAcceptedGeneration != sampledDisplayTiming.generation ||
			rateChanged(lastAcceptedMeasuredRate, measuredDisplayRefreshRate)))
	{
		lastAcceptedMeasuredRate = measuredDisplayRefreshRate;
		lastAcceptedGeneration = sampledDisplayTiming.generation;
		lastAcceptedTick = displayTimingLogTick;
	}

	// A validated DXGI measurement is evidence that the renderer/display timing
	// path is usable, not proof that an HDMI sink has physically locked and not
	// an observation of madVR's internal queues. It selects the proven
	// DirectShow/madVR graph re-prime transaction; it does not size madVR.
	OutputReadinessInput readinessInput;
	// Renderer lifecycle and sampler generations are both readiness boundaries:
	// never carry a validated rate across either one.
	readinessInput.transitionGeneration =
		(static_cast<uint64_t>(m_transitionGeneration) << 32) ^
		(sampledDisplayTiming.generation & 0xffffffffULL);
	readinessInput.correctiveRecoveryGeneration = m_transitionGeneration;
	RendererQueueLaunchDesired readinessQueueContract;
	if (m_queueLaunchContractModel.DesiredForBackend(
			RendererQueueLaunchBackend::DirectShow,
			readinessQueueContract))
	{
		readinessInput.correctiveRecoveryContractRevision =
			readinessQueueContract.effectiveRevision;
	}
	readinessInput.graphOperational =
		m_rendererState == RendererState::RENDERSTATE_RENDERING &&
		m_videoRenderer != nullptr && !m_rendererResetTransitionActive;
	RendererLivenessSnapshot readinessLiveness;
	const bool hasReadinessLiveness = m_activeRendererIsDirectShow &&
		m_videoRenderer && m_videoRenderer->GetLivenessSnapshot(readinessLiveness) &&
		readinessLiveness.supported;
	// An explicit [queue] steady value controls the VP prefill/cushion for this
	// fresh epoch. It never sizes madVR. Without one, retain the proven automatic
	// eight-frame readiness reserve.
	const size_t configuredVpReserveFrames =
		videoProcessorApp.GetQueueSteadyReserveFrames();
	const size_t queueCapacity = hasReadinessLiveness &&
		readinessLiveness.queueCapacity > 0 ?
		readinessLiveness.queueCapacity : 32;
	const size_t requestedVpReserveFrames =
		videoProcessorApp.HasQueueSteadyReserveFrames() ?
		std::min(configuredVpReserveFrames, queueCapacity) :
		std::min<size_t>(8, queueCapacity);
	const uint64_t readinessObservationTick = GetTickCount64();
	readinessInput.observationTickMs = readinessObservationTick;
	if (m_currentGraphPrimeObservedTransitionGeneration !=
		readinessInput.transitionGeneration)
	{
		const bool firstObservedGeneration =
			m_currentGraphPrimeObservedTransitionGeneration == 0;
		const bool rendererGenerationChanged = !firstObservedGeneration &&
			(m_currentGraphPrimeObservedTransitionGeneration >> 32) !=
				(readinessInput.transitionGeneration >> 32);
		m_currentGraphPrimeObservedTransitionGeneration =
			readinessInput.transitionGeneration;
		m_currentGraphPrimeTransitionStartTick = firstObservedGeneration ?
			0 : readinessObservationTick;
		m_currentGraphPrimeEvidenceEpoch = 0;
		m_currentGraphPrimeEvidenceTick = 0;
		m_currentGraphPrimeEvidenceTransitionGeneration = 0;
		if (rendererGenerationChanged)
		{
			m_currentGraphPrimeObservedQueueEpoch = 0;
			m_currentGraphPrimeQueueTransitionGeneration = 0;
		}
	}
	if (hasReadinessLiveness && readinessLiveness.queueEpoch != 0 &&
		m_currentGraphPrimeObservedQueueEpoch != readinessLiveness.queueEpoch)
	{
		// Bind the queue epoch before consuming any convergence proof. A later
		// sampler-generation change cannot relabel an older live epoch as proof
		// for the new output contract.
		m_currentGraphPrimeObservedQueueEpoch = readinessLiveness.queueEpoch;
		m_currentGraphPrimeQueueTransitionGeneration =
			readinessInput.transitionGeneration;
	}
	const bool currentGraphPostResetBoundarySafe = hasReadinessLiveness &&
		readinessLiveness.active && readinessLiveness.queueEpoch != 0 &&
		!readinessLiveness.resetInProgress &&
		!m_rendererResetTransitionActive &&
		!m_outputReadinessGraphReprimeActive &&
		!m_fullscreenRetargetPending &&
		!m_rendererRetirementPending &&
		!m_wantToRestartRenderer &&
		!m_wantToTerminate &&
		!m_directShowRecoveryRebuildRequested &&
		!RendererResetOperationInProgress() &&
		m_rendererTransitionModel.State() == RendererTransitionState::Visible;
	const bool currentGraphBoundarySafe = currentGraphPostResetBoundarySafe &&
		!m_directShowGraphRecoveryAwaitingHealth;
	if (hasReadinessLiveness &&
		readinessLiveness.convergenceAppliedEpoch != 0 &&
		(m_currentGraphPrimeTransitionStartTick == 0 ||
		 readinessLiveness.convergenceAppliedTick >
			m_currentGraphPrimeTransitionStartTick) &&
		(readinessLiveness.convergenceAppliedEpoch !=
			m_currentGraphPrimeEvidenceEpoch ||
		 readinessLiveness.convergenceAppliedTick !=
			m_currentGraphPrimeEvidenceTick))
	{
		m_currentGraphPrimeEvidenceEpoch =
			readinessLiveness.convergenceAppliedEpoch;
		m_currentGraphPrimeEvidenceTick =
			readinessLiveness.convergenceAppliedTick;
		m_currentGraphPrimeEvidenceTransitionGeneration =
			readinessInput.transitionGeneration;
	}
	const bool currentGraphPrimeProven = currentGraphPostResetBoundarySafe &&
		readinessLiveness.convergenceHardBlockRecovered &&
		readinessLiveness.convergenceConvertedQueueWasFull &&
		readinessLiveness.convergenceAppliedEpoch != 0 &&
		readinessLiveness.convergenceAppliedEpoch ==
			readinessLiveness.queueEpoch &&
		m_currentGraphPrimeObservedQueueEpoch ==
			readinessLiveness.queueEpoch &&
		m_currentGraphPrimeQueueTransitionGeneration ==
			readinessInput.transitionGeneration &&
		m_currentGraphPrimeEvidenceEpoch ==
			readinessLiveness.convergenceAppliedEpoch &&
		m_currentGraphPrimeEvidenceTransitionGeneration ==
			readinessInput.transitionGeneration;
	const bool currentGraphPrimeCandidateSameEpoch = hasReadinessLiveness &&
		readinessLiveness.convergenceAppliedEpoch != 0 &&
		readinessLiveness.convergenceAppliedEpoch == readinessLiveness.queueEpoch;
	const uint64_t postProofDeliverySuccesses =
		currentGraphPrimeCandidateSameEpoch &&
		readinessLiveness.currentEpochDeliverySuccessCount >=
			readinessLiveness.convergenceDeliverySuccessCount ?
		readinessLiveness.currentEpochDeliverySuccessCount -
			readinessLiveness.convergenceDeliverySuccessCount : 0;
	// A paced DirectShow Receive is normally in progress for much of every
	// frame period. Its instantaneous ownership bit is not a stall signal;
	// current-epoch successful progress and age are the stable health evidence.
	const bool currentGraphDeliveryRecent = currentGraphPrimeProven &&
		HasRecentCurrentEpochDelivery(
			readinessLiveness, readinessObservationTick, 500);
	if (hasReadinessLiveness &&
		m_outputReadinessResetCompletion.BindStableSnapshot(
			readinessInput.transitionGeneration, readinessLiveness.queueEpoch))
	{
		DebugLog::Log(
			"Output readiness reset completion bound to stable snapshot: "
			"generation=%llu epoch=%llu action=resume-deterministic-prefill",
			static_cast<unsigned long long>(
				readinessInput.transitionGeneration),
			static_cast<unsigned long long>(readinessLiveness.queueEpoch));
	}
	if (hasReadinessLiveness &&
		m_outputReadinessExistingGraphResetCompletion.BindStableSnapshot(
			readinessInput.transitionGeneration, readinessLiveness.queueEpoch))
	{
		m_outputReadinessExistingGraphReservePublishedEpoch = 0;
		DebugLog::Log(
			"Existing graph reset completion bound to stable snapshot: "
			"generation=%llu epoch=%llu action=resume-readiness-adoption",
			static_cast<unsigned long long>(
				readinessInput.transitionGeneration),
			static_cast<unsigned long long>(readinessLiveness.queueEpoch));
	}
	const bool readinessGraphResetCompleted =
		m_outputReadinessResetCompletion.Matches(
			readinessInput.transitionGeneration);
	const bool existingGraphResetCanSatisfyReadiness = hasReadinessLiveness &&
		m_outputReadinessExistingGraphResetCompletion.Matches(
			readinessInput.transitionGeneration) &&
		readinessLiveness.queueEpoch ==
			m_outputReadinessExistingGraphResetCompletion.CompletedEpoch();
	const bool recoveryRecreationCanSatisfyReadiness = hasReadinessLiveness &&
		m_directShowRecoveryRecreatedGeneration == m_transitionGeneration &&
		readinessLiveness.queueEpoch != 0;
	readinessInput.postReadyResetCompleted = readinessGraphResetCompleted ||
		existingGraphResetCanSatisfyReadiness ||
		recoveryRecreationCanSatisfyReadiness;
	readinessInput.postReadyEpoch = readinessGraphResetCompleted ?
		m_outputReadinessResetCompletion.CompletedEpoch() :
		(existingGraphResetCanSatisfyReadiness ?
			m_outputReadinessExistingGraphResetCompletion.CompletedEpoch() :
			(recoveryRecreationCanSatisfyReadiness ?
				readinessLiveness.queueEpoch : 0));
	readinessInput.currentEpochProcessedDepth = hasReadinessLiveness &&
		readinessLiveness.queueEpoch == readinessInput.postReadyEpoch ?
		readinessLiveness.convertedQueueDepth : 0;
	// The pin snapshot can still describe the old reserve while a new policy is
	// being published. Use this generation's selected policy consistently for
	// both reset prefill and the controller's completion criterion.
	readinessInput.reserveFrames = requestedVpReserveFrames;
	readinessInput.currentGraphPrimeProven = currentGraphPrimeProven;
	readinessInput.currentGraphPrimeObservedFullConvertedQueue =
		currentGraphPrimeProven &&
		readinessLiveness.convergenceConvertedQueueWasFull;
	readinessInput.currentGraphBoundarySafe = currentGraphBoundarySafe;
	readinessInput.currentGraphPostResetBoundarySafe =
		currentGraphPostResetBoundarySafe;
	readinessInput.currentGraphDeliveryRecent = currentGraphDeliveryRecent;
	readinessInput.currentGraphPrimeTransitionGeneration =
		currentGraphPrimeCandidateSameEpoch ?
			m_currentGraphPrimeEvidenceTransitionGeneration : 0;
	readinessInput.currentGraphQueueEpoch = hasReadinessLiveness ?
		readinessLiveness.queueEpoch : 0;
	readinessInput.currentGraphPrimeEpoch = currentGraphPrimeCandidateSameEpoch ?
		readinessLiveness.convergenceAppliedEpoch : 0;
	readinessInput.currentGraphPrimeTargetFrames = currentGraphPrimeCandidateSameEpoch ?
		readinessLiveness.convergenceTargetFrames : 0;
	readinessInput.currentGraphRawDepth = hasReadinessLiveness ?
		readinessLiveness.rawQueueDepth : 0;
	readinessInput.currentGraphConvertedDepth = hasReadinessLiveness ?
		readinessLiveness.convertedQueueDepth : 0;
	readinessInput.currentGraphPostProofDeliverySuccesses =
		static_cast<uint32_t>(std::min<uint64_t>(
			postProofDeliverySuccesses,
			std::numeric_limits<uint32_t>::max()));
	readinessInput.currentGraphMaximumSuccessfulDeliveryDurationUs =
		hasReadinessLiveness ?
			readinessLiveness.maximumSuccessfulDeliveryDurationUs : 0;
	readinessInput.currentGraphRetainedSourceBufferCount =
		hasReadinessLiveness ?
			readinessLiveness.retainedSourceBufferCount : 0;
	readinessInput.currentGraphUnexpectedLiveDeliveryGapEvents =
		hasReadinessLiveness ?
			readinessLiveness.unexpectedLiveDeliveryGapEvents : 0;
	readinessInput.currentGraphUnexpectedLiveDeliveryGapSlots =
		hasReadinessLiveness ?
			readinessLiveness.unexpectedLiveDeliveryGapSlots : 0;
	// Phase correction waits for DisplayRefreshRateDecision::Accepted. Output
	// readiness instead uses independently cadence-validated startup evidence,
	// so it need not impose a multi-second first-image blackout.
	readinessInput.displayDecision = startupRateResult.startupValidated ?
		DisplayRefreshRateDecision::Accepted : startupRateResult.decision;
	readinessInput.displayReason = startupRateResult.startupValidated ?
		DisplayRefreshRateReason::Accepted : startupRateResult.reason;
	readinessInput.expectedOutputRefreshHz = activeTargetRefreshRate;
	readinessInput.observedOutputRefreshHz =
		startupRateResult.startupValidated ?
			startupRateResult.startupRateHz :
			sampledDisplayTiming.startupRefreshRateHz;
	const OutputReadinessDecision readinessDecision =
		m_outputReadinessObserver.Observe(readinessInput);
	if (readinessDecision.adoptedCurrentGraph &&
		m_activeRendererIsDirectShow && m_videoRenderer &&
		hasReadinessLiveness)
	{
		m_videoRenderer->SetOutputReadinessDeliveryReserve(
			requestedVpReserveFrames);
		m_outputReadinessExistingGraphReservePublishedEpoch =
			readinessDecision.postReadyEpoch;
		DebugLog::Log(
			"Output readiness adopted recovered current graph: "
			"generation=%llu epoch=%llu target=%zu raw=%zu converted=%zu/%zu "
			"post_proof_success=%llu retained_source=%zu high_water=%zu "
			"oldest_source_ms=%llu max_deliver_us=%llu "
			"madvr_queue=unobservable",
			static_cast<unsigned long long>(
				readinessInput.transitionGeneration),
			static_cast<unsigned long long>(readinessDecision.postReadyEpoch),
			requestedVpReserveFrames,
			readinessLiveness.rawQueueDepth,
			readinessLiveness.convertedQueueDepth,
			readinessLiveness.queueCapacity,
			static_cast<unsigned long long>(postProofDeliverySuccesses),
			readinessLiveness.retainedSourceBufferCount,
			readinessLiveness.retainedSourceBufferHighWater,
			static_cast<unsigned long long>(
				readinessLiveness.oldestRetainedSourceBufferAgeMs),
			static_cast<unsigned long long>(
				readinessLiveness.maximumSuccessfulDeliveryDurationUs));
	}
	if ((existingGraphResetCanSatisfyReadiness ||
		recoveryRecreationCanSatisfyReadiness) &&
		(readinessDecision.state == OutputReadinessState::Prefilling ||
			readinessDecision.state ==
				OutputReadinessState::PostResetValidating ||
			readinessDecision.state == OutputReadinessState::Steady) &&
		m_outputReadinessExistingGraphReservePublishedEpoch !=
			readinessInput.postReadyEpoch)
	{
		// The completed graph reset already re-primed madVR. Publish the VP floor
		// into that fresh epoch rather than adding a second reset/black interval.
		m_videoRenderer->SetOutputReadinessDeliveryReserve(
			requestedVpReserveFrames);
		m_outputReadinessExistingGraphReservePublishedEpoch =
			readinessInput.postReadyEpoch;
		DebugLog::Log(
			"Output readiness adopted %s: generation=%llu "
			"epoch=%llu reserve=%zu VPdepth=%zu/%zu madvr_queue=unobservable",
			recoveryRecreationCanSatisfyReadiness ?
				"recovery renderer recreation" : "existing graph re-prime",
			static_cast<unsigned long long>(
				readinessInput.transitionGeneration),
			static_cast<unsigned long long>(readinessInput.postReadyEpoch),
			requestedVpReserveFrames,
			readinessLiveness.convertedQueueDepth,
			readinessLiveness.queueCapacity);
	}
	if (readinessDecision.requestSerializedPostReadyReset &&
		m_activeRendererIsDirectShow && m_videoRenderer &&
		m_rendererResetCoordinator)
	{
		// Publish before resetting. The DirectShow pin atomically adopts the
		// reserve, then the proven graph stop/reset/run re-primes madVR while
		// the fresh VP epoch rebuilds to that exact floor. VP does not attempt to
		// emulate madVR's independently configurable queues with a guessed burst.
		m_videoRenderer->SetOutputReadinessDeliveryReserve(
			requestedVpReserveFrames);
		const RendererResetCoordinator::SubmissionReceipt receipt =
			RequestRendererReset(RendererResetReason::OutputReadiness,
				true, 0, RendererResetOrigin::AutomaticReadiness,
				readinessInput.transitionGeneration);
		const bool readinessCovered = receipt.accepted &&
			RendererResetHasOrigin(receipt.selectedOriginContributors,
				RendererResetOrigin::AutomaticReadiness);
		if (!readinessCovered)
			m_outputReadinessObserver.RearmResetRequest();
		DebugLog::Log(
			"Output readiness graph re-prime request: generation=%llu "
			"origin=automatic-readiness reserve=%zu accepted=%d "
			"request=%llu disposition=%s selected_request=%llu "
			"contributors=0x%x VPdepth=%zu/%zu "
			"madvr_queue=unobservable",
			static_cast<unsigned long long>(
				readinessInput.transitionGeneration),
			requestedVpReserveFrames, readinessCovered ? 1 : 0,
			static_cast<unsigned long long>(receipt.requestSequence),
			ResetSubmissionDispositionName(receipt.disposition),
			static_cast<unsigned long long>(receipt.selectedSequence),
			static_cast<unsigned int>(
				receipt.selectedOriginContributors),
			hasReadinessLiveness ? readinessLiveness.convertedQueueDepth : 0,
			hasReadinessLiveness ? readinessLiveness.queueCapacity : 0);
	}
	const bool readinessChanged = !m_outputReadinessObservationValid ||
		m_lastObservedOutputReadinessState != readinessDecision.state ||
		m_lastObservedOutputReadinessReason != readinessDecision.reason ||
		m_lastObservedReadinessResetRequest !=
			readinessDecision.requestSerializedPostReadyReset ||
		m_lastObservedReadinessValidationBlockers !=
			readinessDecision.postResetValidationBlockers ||
		m_lastObservedReadinessValidationObservationCount !=
			readinessDecision.postResetValidationStableObservationCount;
	if (readinessChanged)
	{
		DebugLog::Log(
			"Output readiness state: generation=%llu graph=%d "
			"expected=%.6fHz observed=%.6fHz phase=%s/%s startup=%s/%s evidence=%.1fs validated=%d readiness=%s/%s evidence=%.1fs validated=%d state=%s "
			"reason=%s settle=%u/%ums validated_tick=%llu "
			"would_request_reset=%d adopt_prime=%d "
			"prime_epoch=%llu post_proof_success=%u raw=%zu converted=%zu/%zu "
			"retained_source=%zu high_water=%zu oldest_source_ms=%llu "
			"validation=%u/%ums stable=%ums observations=%u blockers=0x%04x "
			"delivery_recent=%d delivery_in_progress=%d last_success_age_ms=%llu "
			"epoch_max_deliver_us=%llu unexpected_gaps=%llu/%llu "
			"corrective_reprime=%d manual_recovery=%d "
			"discard=%d admit=%d deliver=%d",
			static_cast<unsigned long long>(
				readinessInput.transitionGeneration),
			readinessInput.graphOperational ? 1 : 0,
			readinessInput.expectedOutputRefreshHz,
			readinessInput.observedOutputRefreshHz,
			ToString(displayRateResult.decision),
			ToString(displayRateResult.reason),
			ToString(startupRateResult.decision),
			ToString(startupRateResult.reason),
			startupRateInput.startupObservationSeconds,
			startupRateResult.startupValidated ? 1 : 0,
			ToString(readinessRateResult.decision),
			ToString(readinessRateResult.reason),
			readinessRateInput.readinessObservationSeconds,
			readinessRateResult.readinessValidated ? 1 : 0,
			ToString(readinessDecision.state),
			ToString(readinessDecision.reason),
			readinessDecision.postReadySettleElapsedMs,
			readinessDecision.postReadySettleRequiredMs,
			static_cast<unsigned long long>(
				readinessDecision.readinessValidatedTickMs),
			readinessDecision.requestSerializedPostReadyReset ? 1 : 0,
			readinessDecision.adoptedCurrentGraph ? 1 : 0,
			static_cast<unsigned long long>(
				readinessInput.currentGraphPrimeEpoch),
			readinessInput.currentGraphPostProofDeliverySuccesses,
			readinessInput.currentGraphRawDepth,
			readinessInput.currentGraphConvertedDepth,
			queueCapacity,
			hasReadinessLiveness ?
				readinessLiveness.retainedSourceBufferCount : 0,
			hasReadinessLiveness ?
				readinessLiveness.retainedSourceBufferHighWater : 0,
			static_cast<unsigned long long>(hasReadinessLiveness ?
				readinessLiveness.oldestRetainedSourceBufferAgeMs : 0),
			readinessDecision.postResetValidationElapsedMs,
			OutputReadinessController::kPostResetValidationDeadlineMs,
			readinessDecision.postResetValidationStableElapsedMs,
			readinessDecision.postResetValidationStableObservationCount,
			readinessDecision.postResetValidationBlockers,
			readinessInput.currentGraphDeliveryRecent ? 1 : 0,
			hasReadinessLiveness && readinessLiveness.deliveryInProgress ? 1 : 0,
			static_cast<unsigned long long>(hasReadinessLiveness &&
				readinessLiveness.lastDeliverySuccessTick != 0 &&
				readinessObservationTick >=
					readinessLiveness.lastDeliverySuccessTick ?
				readinessObservationTick -
					readinessLiveness.lastDeliverySuccessTick :
				(std::numeric_limits<uint64_t>::max)()),
			static_cast<unsigned long long>(
				readinessInput.currentGraphMaximumSuccessfulDeliveryDurationUs),
			static_cast<unsigned long long>(
				readinessInput.currentGraphUnexpectedLiveDeliveryGapEvents),
			static_cast<unsigned long long>(
				readinessInput.currentGraphUnexpectedLiveDeliveryGapSlots),
			readinessDecision.correctiveReprimeAttempted ? 1 : 0,
			readinessDecision.manualRecoveryRequired ? 1 : 0,
			readinessDecision.discardLiveCapture ? 1 : 0,
			readinessDecision.admitCurrentEpochCapture ? 1 : 0,
			readinessDecision.allowDownstreamDelivery ? 1 : 0);
		m_outputReadinessObservationValid = true;
		m_lastObservedOutputReadinessState = readinessDecision.state;
		m_lastObservedOutputReadinessReason = readinessDecision.reason;
		m_lastObservedReadinessResetRequest =
			readinessDecision.requestSerializedPostReadyReset;
		m_lastObservedReadinessValidationBlockers =
			readinessDecision.postResetValidationBlockers;
		m_lastObservedReadinessValidationObservationCount =
			readinessDecision.postResetValidationStableObservationCount;
	}
	const bool sceneTimingReady =
		displayRateResult.decision == DisplayRefreshRateDecision::Accepted;
	const double sceneTimingElapsedSeconds =
		sampledDisplayTiming.qpcFrequency > 0 &&
		sampledDisplayTiming.measurementStartedQpc > 0 &&
		qpcNow.QuadPart >= sampledDisplayTiming.measurementStartedQpc ?
		static_cast<double>(qpcNow.QuadPart - sampledDisplayTiming.measurementStartedQpc) /
			static_cast<double>(sampledDisplayTiming.qpcFrequency) : 0.0;
	if (displayTiming.lastVBlankQpc <= 0 &&
		sampledDisplayTiming.lastVBlankQpc > 0)
	{
		displayTiming.lastVBlankQpc = sampledDisplayTiming.lastVBlankQpc;
		displayTiming.refreshPeriodQpc = sampledDisplayTiming.refreshPeriodQpc;
		displayTiming.qpcFrequency = sampledDisplayTiming.qpcFrequency;
	}

	double theoreticalCaptureRate = 0.0;
	double measuredCaptureRate = 0.0;
	int measuredCapturePpm = 0;
	bool hasMeasuredCaptureRate = false;
	if (m_rendererState == RendererState::RENDERSTATE_RENDERING &&
		m_videoRenderer && m_captureDeviceVideoState &&
		m_captureDeviceVideoState->valid &&
		m_captureDeviceVideoState->displayMode)
	{
		theoreticalCaptureRate =
			m_captureDeviceVideoState->displayMode->RefreshRateHz();
		hasMeasuredCaptureRate = m_videoRenderer->GetFrameRateAndPPM(
			measuredCaptureRate, measuredCapturePpm);
		if (!hasMeasuredCaptureRate)
			measuredCaptureRate = theoreticalCaptureRate;

		if (m_sceneAwareTimingCorrection)
		{
			// This remains active when the OSD is hidden. Scene correction must not
			// depend on whether diagnostics are visible.
			// Scene correction is valid only when display and delivery run at
			// essentially the same rate. Large differences are frame-rate
			// conversion, not a one-frame drift that can be hidden at a scene cut.
			m_videoRenderer->SetSceneTimingRates(
				displayRefreshRate, measuredCaptureRate);
			m_videoRenderer->SetSceneTimingReadiness(
				sceneTimingReady, sampledDisplayTiming.intervalsObserved);
			if (sceneTimingReady)
				m_videoRenderer->SetSceneTimingPhase(
					displayTiming.lastVBlankQpc,
					displayTiming.refreshPeriodQpc,
					displayTiming.qpcFrequency);
			else
				m_videoRenderer->SetSceneTimingPhase(0, 0, 0);
		}
		else
		{
			// Clear stale predictions and avoid Scene Detect timing work while the
			// feature is off. Display-rate diagnostics continue independently.
			m_videoRenderer->SetSceneTimingRates(0.0, 0.0);
			m_videoRenderer->SetSceneTimingReadiness(false, 0);
			m_videoRenderer->SetSceneTimingPhase(0, 0, 0);
		}
	}

	// Sample independently of OSD visibility and scene-correction mode. Never
	// treat the theoretical capture fallback as measured drift evidence.
	CadenceIntervalEstimate::Contract cadenceContract;
	cadenceContract.monitor = monitorDeviceName;
	cadenceContract.signalGeneration = m_captureDevice ? m_captureDevice->InputSignalGeneration() : 0;
	cadenceContract.captureNominalHz = nominalInputRefreshRate;
	cadenceContract.displayNominalHz = activeTargetRefreshRate;
	cadenceContract.overrideHz = displayRefreshRateOverridden ?
		configuredDisplayRefreshRate : 0.0;
	cadenceContract.rateSource = displayRefreshRateOverridden ? 1 :
		(madVRDetectedRefreshRateKnown ? 2 : 3);
	double osdPhysicalDisplayRate = OsdTimingPolicy::WarmingEnabled ?
		CadenceIntervalEstimate::SelectPhysicalDisplayRate(
			displayRateResult, readinessRateResult, startupRateResult) :
		OsdTimingPolicy::DisplayRate(displayRateInput);
	if (!OsdTimingPolicy::WarmingEnabled && osdPhysicalDisplayRate <= 0.0)
		osdPhysicalDisplayRate = OsdTimingPolicy::DisplayRate(startupRateInput);
	const double cadenceDisplayRate = displayRefreshRateOverridden ?
		configuredDisplayRefreshRate : (madVRDetectedRefreshRateKnown ?
			madVRDetectedRefreshRate :
			osdPhysicalDisplayRate);
	const bool cadenceCaptureActive =
		m_rendererState == RendererState::RENDERSTATE_RENDERING &&
		m_cadenceInputLocked != InputLocked::NO &&
		m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING &&
		m_captureDeviceVideoState && m_captureDeviceVideoState->valid;
	const bool cadenceWaitingForRates = cadenceCaptureActive &&
		(!hasMeasuredCaptureRate || cadenceDisplayRate <= 0.0);
	// One read of the observer's nonblocking snapshot. This UI-only trend
	// does not select images, alter the scene target or schedule delay actions.
	ObservedPresentationV3 driftSample{};
	const auto* driftRenderer = dynamic_cast<const LibplaceboPluginVideoRenderer*>(m_videoRenderer.get());
	// Check window stacking independently of OSD visibility, measured
	// clock availability and drift overrides. Never run this on a preview.
	const bool fullscreenPlayback = driftRenderer && cadenceCaptureActive &&
		!m_wantToTerminate && !m_wantToRestartRenderer && !m_windowedFullScreenMode &&
		m_fullScreenVideoWindow && displayWindow == m_fullScreenVideoWindow->GetHWND() &&
		m_rendererFullscreenCheck.GetCheck() == BST_CHECKED;
	const bool trendEligible = cadenceContract.rateSource == 3 && !cadenceWaitingForRates &&
		cadenceCaptureActive && m_captureDeviceVideoState->displayMode &&
		!m_captureDeviceVideoState->displayMode->IsInterlaced();
	const bool showPresentMode = m_statsOverlayRequestedVisible && cadenceCaptureActive;
	const bool measureDisplayRate = driftRenderer && cadenceCaptureActive && cadenceContract.rateSource == 3;
	const bool observedDisplay = driftRenderer && (fullscreenPlayback || measureDisplayRate || showPresentMode) &&
		m_osdPlaybackSession.CurrentPhase() == OsdPlaybackSession::Phase::Counting &&
		driftRenderer->GetObservedPresentation(driftSample);
	// Use only for the Display Rate row. Keep renderer timing, D/R and
	// planned corrections independent of this measurement. A missed
	// nonblocking read falls back immediately, preserving history only
	// if the next publication can prove continuity.
	if (!measureDisplayRate ||
		m_osdPlaybackSession.CurrentPhase() != OsdPlaybackSession::Phase::Counting)
		m_osdDisplayRate.Reset();
	if (m_cadenceInputLocked == InputLocked::NO)
		m_osdClockOffset.Reset();
	double measuredOffsetMs = 0;
	const bool haveMeasuredOffset = observedDisplay &&
		m_osdClockOffset.Observe(driftSample, measuredOffsetMs, cadenceContract.signalGeneration, driftSample.progress);
	const double presentMonHz = measureDisplayRate && observedDisplay ?
		m_osdDisplayRate.Observe(driftSample) : 0.0;
	const double fallbackHz = OsdTimingPolicy::WarmingEnabled ?
		(displayRefreshRate > 0.0 ? displayRefreshRate :
			sampledDisplayTiming.refreshRateHz) : cadenceDisplayRate;
	const double osdDisplayHz = presentMonHz > 0.0 ? presentMonHz : fallbackHz;
	const auto flipTick = GetTickCount64();
	const bool watchOutput = FullscreenEdgeWatch::Eligible(fullscreenPlayback,
		m_fullscreenFlipRecovery.Preferred(), m_fullscreenMonitorName.GetString(),
		activeTargetRefreshRate > 0.0 ? m_osdTargetName.monitorFriendlyDeviceName : nullptr,
		fullscreenPlayback && m_captureDevice && driftRenderer->HasPresentedLiveFrame());
	const uint64_t frames = watchOutput ? m_captureDevice->VideoFrameCapturedCount() : 0;
	const bool advanced = m_fullscreenEdgeProgress.Advanced(frames);
	if (!watchOutput) {
		StopFullscreenEdgeWatch();
	} else if (advanced) {
		const auto monitor = ::MonitorFromWindow(displayWindow, MONITOR_DEFAULTTONULL);
		const HWND bar = monitor ? FindPlaybackTaskbar(monitor) : nullptr;
		if (!bar) {
			StopFullscreenEdgeWatch();
		} else {
			if (m_fullscreenEdgeWatch.Host() != displayWindow || m_fullscreenEdgeWatch.Taskbar() != bar ||
				m_fullscreenEdgeWatch.Monitor() != monitor)
				StopFullscreenEdgeWatch();
			const bool start = !m_fullscreenEdgeWatch.Host();
			m_fullscreenEdgeWatch.Arm(displayWindow, monitor, bar, flipTick);
			if (start) {
				if (SetTimer(FULLSCREEN_EDGE_TIMER_ID, FullscreenEdgeWatch::IntervalMs, nullptr)) {
					const bool watching = WatchShellOrder(GetSafeHwnd(), bar);
					DebugLog::Log("VP fullscreen edge watch: host=%p bar=%p output=%S shell_events=%d",
						reinterpret_cast<void*>(displayWindow), reinterpret_cast<void*>(bar),
						m_osdTargetName.monitorFriendlyDeviceName, watching ? 1 : 0);
				} else
					StopFullscreenEdgeWatch();
			}
		}
	}
	const auto flipAction = m_fullscreenFlipRecovery.Observe(
		fullscreenPlayback && observedDisplay ? &driftSample : nullptr, flipTick);
	if (flipAction == FullscreenFlipRecovery::Action::Inspect)
		RecoverFullscreenStack(displayWindow, reinterpret_cast<HMONITOR>(driftSample.monitor),
			m_fullscreenFlipRecovery, flipTick);
	else if (flipAction == FullscreenFlipRecovery::Action::Restored)
		DebugLog::Log("VP fullscreen flip recovery: Independent Flip confirmed");
	else if (flipAction == FullscreenFlipRecovery::Action::Unconfirmed)
		DebugLog::Log("VP fullscreen flip recovery: still composed after window adjustment");
	// During startup the renderer can already see composition, but its
	// delay may still change. Never use a mode-only report as drift evidence.
	const bool observedDrift = observedDisplay && trendEligible && driftSample.totalMs > 0;
	const bool wasRecoveringTrend = m_cadenceIntervalEstimate.RecoveringTrend();
	const auto priorTrend = m_cadenceIntervalEstimate.LastObservation();
	const auto priorMisses = m_cadenceIntervalEstimate.MissedReads();
	const auto priorReason = m_cadenceIntervalEstimate.PauseReason();
	const double spanMs = observedDrift && priorTrend.screen && priorTrend.frequency>0 &&
		priorTrend.frequency==driftSample.frequency ?
		(driftSample.screen-priorTrend.screen)*1000.0/priorTrend.frequency : -1.0;
	if (observedDrift && m_osdClockOffset.StepChanged()) {
		// Do not fit a clock slope across a source or refresh step, even
		// if the net timing change in this UI interval was zero.
		const auto& p=driftSample.progress;
		const auto& adjustment=driftSample.adjustment;
		const bool plannedDrop=adjustment.direction<0 && p.Matches(-1,adjustment.source);
		const char* reason=plannedDrop ? "planned_drop" : p.plannedRepeat ? "planned_repeat" :
			p.refreshes>1 ? "held_refresh" :
			p.source==p.priorSource ? "source_reuse" :
			p.source>p.priorSource+1 ? "source_skip" : "scanout_step";
		m_cadenceIntervalEstimate.PauseRenderer(reason);
		DebugLog::Log("OSD scanout event: serial=%llu from=%llu to=%llu refreshes=%u skipped=%llu reused=%llu held=%llu accounted_ms=%.4f retained_s=%.3f",
			p.serial,p.priorSource,p.source,p.refreshes,p.skipped,p.reused,p.held,
			m_osdClockOffset.AccountedMs(),m_cadenceIntervalEstimate.TrendSeconds());
	}
	if (!cadenceCaptureActive && cadenceContract.signalGeneration && m_cadenceInputLocked == InputLocked::YES)
		m_cadenceIntervalEstimate.PauseRenderer("capture_inactive");
	else
		m_cadenceIntervalEstimate.Update(GetTickCount64(),
			hasMeasuredCaptureRate && cadenceCaptureActive ? measuredCaptureRate : 0.0,
			cadenceDisplayRate, cadenceContract, cadenceWaitingForRates, observedDrift ? &driftSample : nullptr);
	if (wasRecoveringTrend != m_cadenceIntervalEstimate.RecoveringTrend()) {
		const double retained = m_cadenceIntervalEstimate.TrendSeconds();
		const bool paused=m_cadenceIntervalEstimate.RecoveringTrend();
		DebugLog::Log("OSD trend recovery: state=%s retained_s=%.3f source=%llu mode=%u gaps=%llu"
			" reason=%s prior_source=%llu span_ms=%.3f missed_reads=%u prior_gaps=%llu"
			" shown=%llu prior_shown=%llu intervals=%llu prior_intervals=%llu delay_ms=%.4f prior_delay_ms=%.4f error=%u",
			paused ? "paused" : retained > 0 ? "resumed" : "reset",
			retained, driftSample.source, static_cast<unsigned>(driftSample.mode), driftSample.counts.gaps,
			paused ? m_cadenceIntervalEstimate.PauseReason() : priorReason,
			priorTrend.source,spanMs,priorMisses,priorTrend.counts.gaps,
			driftSample.counts.displayed,priorTrend.counts.displayed,driftSample.counts.intervals,
			priorTrend.counts.intervals,driftSample.totalMs,priorTrend.totalMs,driftSample.counts.error);
	} else if (!wasRecoveringTrend && priorMisses && !m_cadenceIntervalEstimate.MissedReads() &&
		observedDrift && m_cadenceIntervalEstimate.TrendSeconds()>0 &&
		m_cadenceIntervalEstimate.LastObservation().source==driftSample.source &&
		driftSample.source>priorTrend.source && driftSample.screen>priorTrend.screen &&
		priorTrend.counts.cutoff==driftSample.counts.cutoff && priorTrend.counts.gaps==driftSample.counts.gaps) {
		DebugLog::Log("OSD trend read: result=continued missed_reads=%u prior_source=%llu source=%llu span_ms=%.3f gaps=%llu retained_s=%.3f",
			priorMisses,priorTrend.source,driftSample.source,spanMs,driftSample.counts.gaps,m_cadenceIntervalEstimate.TrendSeconds());
	} else if (!priorMisses && m_cadenceIntervalEstimate.MissedReads()) {
		DebugLog::Log("OSD trend read: result=missed reason=%s prior_source=%llu",
			cadenceWaitingForRates ? "rates_pending" : !cadenceCaptureActive ? "capture_inactive" :
			!observedDisplay ? "presentation_unavailable" : !trendEligible ? "ineligible" :
			!driftSample.counts.fresh ? "stale" : !(driftSample.totalMs>0) ? "delay_unavailable" : "loss_notification",
			priorTrend.source);
	}
	const ULONGLONG cadenceLogTick = GetTickCount64();
	if (cadenceCaptureActive &&
		cadenceLogTick - m_lastCadenceIntervalLogTick >= (DebugLog::IsEnhancedLoggingEnabled() ? 10000 : 60000))
	{
		m_lastCadenceIntervalLogTick = cadenceLogTick;
		if (haveMeasuredOffset)
			DebugLog::Log("OSD measured offset: origin_ms=%.4f offset_ms=%.4f sample_ms=%.4f correction_target_ms=%.4f",
				m_osdClockOffset.OriginMs(), measuredOffsetMs, driftSample.totalMs, driftSample.referenceMs);
		if (measureDisplayRate)
			DebugLog::Log("OSD display rate: source=%s hz=%.9f dxgi_hz=%.9f",
				presentMonHz > 0.0 ? "presentmon" : "dxgi", osdDisplayHz, fallbackHz);
		DebugLog::Log(
			"OSD cadence interval: capture_hz=%.9f display_hz=%.9f "
			"source=%d evidence_s=%.1f mean_difference_hz=%.9f holding=%d "
			"method=%s trend_s=%.1f estimate_hz=%.9f status=%S",
			hasMeasuredCaptureRate ? measuredCaptureRate : 0.0,
			cadenceDisplayRate, cadenceContract.rateSource,
			m_cadenceIntervalEstimate.EvidenceSeconds(),
			m_cadenceIntervalEstimate.MeanDifferenceHz(),
			m_cadenceIntervalEstimate.HoldingMeasurements() ? 1 : 0,
			m_cadenceIntervalEstimate.UsingTrend() ? "presentmon" : "rates",
			m_cadenceIntervalEstimate.TrendSeconds(),
			m_cadenceIntervalEstimate.EstimatedDifferenceHz(),
			m_cadenceIntervalEstimate.Text().c_str());
	}

	const bool nativeOverlay = m_statsOverlayRequestedVisible && m_videoRenderer &&
		m_videoRenderer->SupportsNativeStatsOverlay();
	const bool nativeSweepBanner = (m_activeOutputSweepRunning ||
		m_activeOutputSweepSummaryVisible) &&
		!m_activeOutputSweepPaused && m_activeOutputSweepShowInfo && m_videoRenderer &&
		m_videoRenderer->SupportsNativeStatsOverlay();
	const IVideoRenderer* const statsRenderer = m_videoRenderer.get();
	if (statsRenderer != m_cpuUsageRenderer ||
		m_transitionGeneration != m_cpuUsageRendererGeneration)
	{
		m_processCpuUsage.Reset();
		PauseOsdTrend(m_cadenceIntervalEstimate,"renderer_transition");
		m_aspectRatioOsd.Reset();
		m_cpuUsageRenderer = statsRenderer;
		m_cpuUsageRendererGeneration = m_transitionGeneration;
		m_loggedCpuPeakPercent = 0.0;
	}
	// CPU accounting is session telemetry, not an OSD paint effect. Sample on
	// the existing one-second UI timer even while Ctrl+I is hidden, so reopening
	// the panel cannot average the whole hidden interval or miss its peak.
	if (statsRenderer)
	{
		m_processCpuUsage.Sample();
		const uint64_t cpuLogTick = GetTickCount64();
		if (m_processCpuUsage.Valid() && cpuLogTick - m_lastCpuLoadLogTick >= (DebugLog::IsEnhancedLoggingEnabled() ? 10000 : 60000))
		{
			m_lastCpuLoadLogTick = cpuLogTick;
			DebugLog::Log(
				"Process CPU load: window_s=10 avg_pct=%.2f max_pct=%.2f processors=%lu generation=%llu note=process-wide-time-weighted-share-of-whole-machine",
				m_processCpuUsage.WindowAveragePercent(),
				m_processCpuUsage.WindowPeakPercent(),
				static_cast<unsigned long>(m_processCpuUsage.Processors()),
				static_cast<unsigned long long>(m_transitionGeneration));
		}
		if (m_processCpuUsage.ConsumeNewPeak() &&
			m_processCpuUsage.SessionPeakIsAnomalous() &&
			m_processCpuUsage.SessionPeakPercent() >=
				m_loggedCpuPeakPercent + CPU_PEAK_LOG_STEP_PERCENT)
		{
			m_loggedCpuPeakPercent = m_processCpuUsage.SessionPeakPercent();
			DebugLog::Log(
				"Process CPU peak: percent=%.1f baseline=%.1f processors=%lu note=share-of-whole-machine",
				m_processCpuUsage.SessionPeakPercent(),
				m_processCpuUsage.AveragePercent(),
				static_cast<unsigned long>(m_processCpuUsage.Processors()));
		}
	}
	// Preserve the requested visibility through renderer handoff. The next
	// refresh submits to the native API once ready; never create a desktop OSD.
	if (!m_statsOverlay || !m_lastStatsData)
		return;
	const auto statsTick = GetTickCount64();
	const bool presentedLiveFrame = cadenceCaptureActive && m_videoRenderer &&
		m_videoRenderer->HasPresentedLiveFrame();
	const bool finishingWarmup = m_osdPlaybackSession.CurrentPhase() == OsdPlaybackSession::Phase::WarmingUp;
	const bool snapshotBaseline = m_osdPlaybackSession.Update(statsTick, cadenceCaptureActive, presentedLiveFrame,
		m_captureDevice ? m_captureDevice->InputSignalGeneration() : 0,
        !m_activeRendererIsDirectShow && m_rendererFirstFrameRevealPendingGeneration != 0);
	if (!nativeOverlay && !nativeSweepBanner && !snapshotBaseline && !resetCounters)
		return;

	StatsData stats;
	stats.enhancedLogging = DebugLog::IsEnhancedLoggingEnabled();
	stats.cadenceIntervalEstimate = m_cadenceIntervalEstimate.Text().c_str();
	stats.outputSweep = m_activeOutputSweepStatus;
	stats.surfaceMode = m_fullScreenVideoWindow &&
		::IsWindow(m_fullScreenVideoWindow->GetHWND()) ?
		TEXT("Fullscreen") : TEXT("Windowed");
	if (activeTargetRefreshRate > 0 && m_osdTargetName.monitorFriendlyDeviceName[0])
	{
		stats.surfaceMode += L" / ";
		stats.surfaceMode += m_osdTargetName.monitorFriendlyDeviceName;
	}
	const bool sameStatsTelemetryGeneration = statsRenderer != nullptr &&
		statsRenderer == m_lastStatsTelemetryRenderer &&
		m_transitionGeneration == m_lastStatsTelemetryGeneration;

	// Video format info
	if (m_captureDeviceVideoState && m_captureDeviceVideoState->valid)
	{
		// Resolution
		stats.resolution.Format(_T("%u x %u"),
			m_captureDeviceVideoState->displayMode->FrameWidth(),
			m_captureDeviceVideoState->displayMode->FrameHeight());

		// Refresh rate
		stats.refreshRate = m_captureDeviceVideoState->displayMode->RefreshRateHz();
		stats.displayRefreshRate = osdDisplayHz;
		stats.displayRefreshRateOverridden = displayRefreshRateOverridden;
		if (presentMonHz <= 0.0 && !displayRefreshRateOverridden &&
			displayRateResult.decision !=
				DisplayRefreshRateDecision::Accepted)
		{
			if (OsdTimingPolicy::WarmingEnabled ||
				displayRateResult.decision != DisplayRefreshRateDecision::Warming)
			{
				stats.displayRefreshRateStatus.Format(TEXT("%S"),
					ToString(displayRateResult.decision));
			}
		}
		stats.sceneTimingIntervals = sampledDisplayTiming.intervalsObserved;
		stats.sceneTimingElapsedSeconds = sceneTimingElapsedSeconds;
		stats.sceneTimingReady = sceneTimingReady;

		// Candidates retained for a replacement graph are not the live input.
		// During a rejected update or teardown keep the wire observation explicit
		// while marking effective renderer color information unavailable.
		const auto inputColor = m_osdAcceptedInputColor.Describe(
			m_captureDeviceVideoState,
			m_videoRenderer && m_rendererState == RendererState::RENDERSTATE_RENDERING);
		stats.eotf = inputColor.eotf.c_str();
		stats.colorspace = inputColor.colorspace.c_str();

        // Older plugins lack the optional per-frame HDR export. Their fallback
        // must come from the same accepted input as EOTF/colorspace, never a
        // pending/rejected candidate renderer configuration.
        const HDRData* acceptedHdr = m_osdAcceptedInputColor.Hdr(
            m_videoRenderer && m_rendererState == RendererState::RENDERSTATE_RENDERING);
        if (acceptedHdr)
            stats.hdr10 = FormatOsdHdr10(acceptedHdr->maxCll, acceptedHdr->maxFall,
                acceptedHdr->masteringDisplayMinLuminance,
                acceptedHdr->masteringDisplayMaxLuminance);

		// Pixel Format
		stats.pixelFormat = ToString(m_captureDeviceVideoState->videoFrameEncoding);
	}

	// Active Rendering / DTM profile ("display" group, [vprenderer.<name>]),
	// shown by its configured label when it has one, as the profile overlay does.
	if (const auto snapshot = m_profileRuntime.GetSnapshot())
	{
		const auto display = snapshot->effectiveSelections.find("display");
		if (display != snapshot->effectiveSelections.end() &&
			!display->second.empty())
		{
			std::string name = RendererProfileConfig::FormatSelection(display->second);
			std::string label;
			if (snapshot->configuration)
				snapshot->configuration->TryGetString(ProfileSectionIdentity::Resolve(
					*snapshot->configuration, "vprenderer", name), "label", label);
			stats.dtmProfile = StatsData::DtmDisplayName(CString(name.c_str()), StatsData::ProfileText(label));
		}
	}

	// Renderer settings and capture metrics
	if (m_captureDevice)
	{
		stats.frameOffsetMs = GetTimingClockFrameOffsetMs();
		stats.hwLatencyMs = m_captureDevice->HardwareLatencyMs();
	}

	// Method - get from renderer DirectShow start/stop time method combo
	int methodIndex = m_rendererDirectShowStartStopTimeMethodCombo.GetCurSel();
	if (methodIndex >= 0)
	{
		DirectShowStartStopTimeMethod method = (DirectShowStartStopTimeMethod)m_rendererDirectShowStartStopTimeMethodCombo.GetItemData(methodIndex);
		stats.method = ToString(method);
	}
	else
	{
		stats.method = TEXT("---");
	}

	if (const auto profileSnapshot = m_profileRuntime.GetSnapshot())
	{
		const auto& viewport = profileSnapshot->viewport;
		const std::string& profileName = viewport.profileLabel.empty() ?
			viewport.profile : viewport.profileLabel;
		if (viewport.hasScreenAspect)
		{
			stats.viewport.Format(TEXT("%S (%S)"), profileName.c_str(),
				viewport.screenAspectInput.c_str());
			const auto known = AspectRatioOsd::Classify(viewport.screenAspect.value);
			if (known.target >= 0)
			{
				stats.viewport += TEXT(" [");
				stats.viewport += known.name.c_str();
				stats.viewport += TEXT("]");
			}
		}
		else
			stats.viewport.Format(TEXT("%S (renderer native)"),
				profileName.c_str());
	}
	else
	{
		stats.viewport = TEXT("default (renderer native)");
	}

	if (m_rendererSceneCorrectionModeCombo.GetCurSel() >= 0)
		m_rendererSceneCorrectionModeCombo.GetLBText(
			m_rendererSceneCorrectionModeCombo.GetCurSel(),
			stats.sceneDetectMode);
	else
		stats.sceneDetectMode = TEXT("Off");
	if (m_sceneAwareTimingCorrection && IsAlphaRendererSelected())
		stats.sceneDetectMode = TEXT("Correction");

	// Queue stats
	if (m_rendererState == RendererState::RENDERSTATE_RENDERING && m_videoRenderer)
	{
		const int selectedRenderer = m_rendererCombo.GetCurSel();
		const RendererId* renderer = selectedRenderer >= 0 ?
			reinterpret_cast<const RendererId*>(m_rendererCombo.GetItemData(selectedRenderer)) : nullptr;
		stats.isAlphaRenderer = renderer &&
			renderer->backend == RendererBackend::LIBPLACEBO;
		if (renderer)
			stats.rendererName = renderer->name;
		else
			stats.rendererName = stats.isAlphaRenderer ?
				TEXT("VP Renderer") : TEXT("DirectShow");
		if (stats.isAlphaRenderer)
		{
			DetectedPictureAspect detected;
			if (m_videoRenderer->GetDetectedPictureAspect(detected))
			{
				const auto& label = m_aspectRatioOsd.Update(detected, GetTickCount64());
				stats.aspectRatio = label.ratio.c_str();
				stats.aspectName = label.name.c_str();
			}
			else if (sameStatsTelemetryGeneration && m_lastStatsData)
			{
				// A busy render lock cannot blank the last displayed label.
				stats.aspectRatio = m_lastStatsData->aspectRatio;
				stats.aspectName = m_lastStatsData->aspectName;
			}
		}
		stats.rawQueueSize = m_videoRenderer->GetFrameQueueSize();
		stats.convertedQueueSize = m_videoRenderer->GetConvertedQueueSize();
		stats.currentQueueSize = stats.rawQueueSize + stats.convertedQueueSize;
		stats.maxQueueSize = GetRendererVideoFrameQueueSizeMax();
		stats.isQueueFull = (stats.currentQueueSize >= stats.maxQueueSize);

		RendererLatencySnapshot latencySnapshot;
		if (m_videoRenderer->GetLatencySnapshot(latencySnapshot))
		{
			stats.vpInternalLatencyKnown = true;
			stats.scheduledLatencyKnown =
				latencySnapshot.scheduledPresentationKnown;
			stats.vpInternalLatencyMs = latencySnapshot.vpInternalMs;
			stats.dsScheduleLeadMs = latencySnapshot.dsScheduleLeadMs;
			stats.scheduledLatencyMs = latencySnapshot.scheduledLatencyMs;
		}
		else if (stats.isAlphaRenderer)
		{
			stats.vpInternalLatencyKnown = true;
			stats.vpInternalLatencyMs = std::max(0.0,
				m_videoRenderer->ExitLatencyMs() -
				m_videoRenderer->EntryLatencyMs());
		}
		const auto* libplaceboRenderer =
			dynamic_cast<const LibplaceboPluginVideoRenderer*>(m_videoRenderer.get());
		if (stats.isAlphaRenderer)
		{
			stats.presentationTargetTimingKnown =
				m_videoRenderer->GetPresentationTargetTiming(
					stats.presentationTargetLeadMs,
					stats.captureToPresentationTargetMs);
			if (!stats.presentationTargetTimingKnown && libplaceboRenderer &&
				libplaceboRenderer->GetEstimatedPresentationDelay(stats.presentationTargetLeadMs,
					stats.captureToPresentationTargetMs))
			{
				stats.presentationTargetTimingKnown = true;
				stats.presentationTargetTimingEstimated = true;
			}
			if (!stats.presentationTargetTimingKnown)
				m_videoRenderer->GetPresentationTimingStatus(stats.presentationTimingStatus);
		}
		// HDR10 and Measured from the frame libplacebo last tone mapped. A
		// frame with Dolby Vision metadata has no CLL/FALL; its scene values
		// (L1) are appended to libplacebo's own detection, which may still
		// run beside them.
		RendererHdrStatus hdrStatus;
		stats.hasPlaybackCounters = libplaceboRenderer && libplaceboRenderer->GetPlaybackCounters(stats);
        if (stats.hasPlaybackCounters)
            libplaceboRenderer->GetDisplayCounters(stats.displayCounters, snapshotBaseline,
                snapshotBaseline && finishingWarmup, &stats.headroom, &stats.filmCadence, &stats.filmFiActive);
        if (observedDisplay && !snapshotBaseline && presentedLiveFrame)
        {
            // A qualified short fit or a full measured-rate window can
            // describe drift. Only a mature fit can forecast threshold crossing.
            const auto& estimate = m_cadenceIntervalEstimate;
            const bool haveEstimate = trendEligible && !estimate.HoldingMeasurements() &&
                (estimate.UsingTrend() || estimate.EvidenceSeconds() >= DisplayDelayTrend::ProjectionSeconds);
            stats.SetObservedPresentation(driftSample, estimate.ProjectionHz(),
                haveEstimate ? estimate.EstimatedDifferenceHz() : 0.0, !estimate.UsingTrend());
            if (stats.observedPresentMode==3 && !stats.displayCounters.error &&
                DisplayEventsUnchanged(driftSample.counts,stats.displayCounters)) {
                stats.adjustment=driftSample.adjustment;
            }
            if (haveEstimate && estimate.UsingTrend())
                stats.driftEvidenceSeconds = estimate.TrendSeconds();
        }
        if (snapshotBaseline)
            m_videoDelay.Arm(finishingWarmup && stats.hasPlaybackCounters &&
                m_profileRuntime.HasActionForEvent("renderer.delay_ready") ? stats.displayCounters.cutoff : 0);
		if (libplaceboRenderer && libplaceboRenderer->GetHdrStatus(hdrStatus))
		{
            stats.hdr10 = HdrOsdFormatting::Static(hdrStatus);
            stats.measuredHdr = HdrOsdFormatting::Measured(hdrStatus);
		}
		RendererRenderLoad renderLoad;
		if (m_videoRenderer->GetRenderLoad(renderLoad))
		{
			stats.renderLoadKnown = true;
            stats.processingPerformance = renderLoad.processing;
			stats.renderLoadGpuValid = renderLoad.gpuValid;
			stats.renderLoadSettling = renderLoad.settling;
			stats.renderLoadFrames = renderLoad.frames;
			stats.renderLoadFramePeriodMs = renderLoad.framePeriodMs;
			stats.renderLoadFramePeriodFromRenderCadence =
				renderLoad.framePeriodFromRenderCadence;
			stats.renderLoadWindowSeconds = renderLoad.windowSeconds;
			stats.renderLoadGpuLastMs = renderLoad.gpu.last;
			stats.renderLoadGpuAvgMs = renderLoad.gpu.average;
			stats.renderLoadGpuPeakMs = renderLoad.gpu.peak;
			stats.renderLoadGpuPercentValid =
				renderLoad.gpuLoadPercentValid;
			stats.renderLoadGpuAvgPercent =
				renderLoad.gpuAverageLoadPercent;
			stats.renderLoadGpuPercent = renderLoad.gpuLoadPercent;
			stats.renderLoadGpuWorstLoadMs = renderLoad.gpuWorstLoadMs;
			stats.renderLoadGpuFrames = renderLoad.gpuFrames;
			stats.renderLoadRenderAvgMs = renderLoad.render.average;
			stats.renderLoadRenderPeakMs = renderLoad.render.peak;
			stats.renderLoadSwapAvgMs = renderLoad.swap.average;
			stats.renderLoadSessionPeakValid = renderLoad.sessionPeakValid;
			stats.renderLoadSessionFrames = renderLoad.sessionFrames;
			stats.renderLoadSessionGpuFrames = renderLoad.sessionGpuFrames;
			stats.renderLoadSessionGpuPeakMs = renderLoad.sessionGpuPeakMs;
			stats.renderLoadSessionGpuPercentValid =
				renderLoad.sessionGpuPercentValid;
			stats.renderLoadSessionGpuPercent = renderLoad.sessionGpuPercent;
			stats.renderLoadSessionGpuWorstLoadMs =
				renderLoad.sessionGpuWorstLoadMs;
		}

		// CPU is sampled here rather than in the renderer because it is a
		// property of the whole process - capture and pixel-format conversion
		// cost more CPU than the render call does.
		if (m_processCpuUsage.Valid())
		{
			stats.cpuUsageKnown = true;
			stats.cpuUsageAvgPercent =
				m_processCpuUsage.WindowAveragePercent();
			stats.cpuUsagePeakPercent =
				m_processCpuUsage.WindowPeakPercent();
		}
		stats.queueDroppedFrames = m_videoRenderer->DroppedFrameCount();

		stats.sceneDetectCorrectionDrops = m_videoRenderer->SceneAwareCorrectionDropCount();
		stats.sceneDetectCorrectionRepeats = m_videoRenderer->SceneAwareCorrectionRepeatCount();
		stats.sceneDetectDetected = m_videoRenderer->SceneAwareDetectedCount();
		stats.sceneTimingRatesCompatible =
			m_videoRenderer->SceneTimingRatesCompatible();
		m_videoRenderer->GetSceneTimingStatus(stats.sceneTimingStatus);
		stats.sceneCorrectionPredictionValid =
			m_videoRenderer->GetSceneTimingPrediction(
				stats.sceneSecondsUntilCorrection,
				stats.sceneSecondsUntilPlan,
				stats.sceneCorrectionAction,
				stats.sceneCorrectionPlanned);
		int dueAction = 0;
		stats.sceneCorrectionDue =
			m_videoRenderer->GetSceneTimingDueStatus(
				dueAction, stats.sceneCorrectionBlockReason);
		if (stats.sceneCorrectionDue && dueAction != 0)
			stats.sceneCorrectionAction = dueAction;
		stats.sceneLastCorrectionValid =
			m_videoRenderer->GetSceneTimingLastCorrection(
				stats.sceneLastCorrectionAction,
				stats.sceneLastCorrectionSecondsFromDeadline,
				stats.sceneLastCorrectionTick);
		stats.activeShaderRule = m_videoRenderer->ActiveShaderRule();
		stats.activeShaders = m_videoRenderer->ActiveShaders();
	}
	// These getters read renderer-owned cached telemetry even while a graph
	// temporarily stops rendering. A handled empty result is authoritative
	// invalidation; only unsupported getters may use same-generation fallback.
	const bool outputHandled = m_videoRenderer &&
		m_videoRenderer->GetOutputModeInfo(stats.outputMode);
	const bool lutHandled = m_videoRenderer &&
		m_videoRenderer->GetDisplayLutInfo(stats.displayLut);
	OsdTelemetryText::ApplyFallback(stats.outputMode, outputHandled,
		sameStatsTelemetryGeneration, m_lastStatsData ? &m_lastStatsData->outputMode : nullptr);
	OsdTelemetryText::ApplyFallback(stats.displayLut, lutHandled,
		sameStatsTelemetryGeneration, m_lastStatsData ? &m_lastStatsData->displayLut : nullptr);

	// Capture device frame counts
	if (m_captureDeviceState == CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING && m_captureDevice)
	{
		const uint64_t totalCapturedFrames =
			m_captureDevice->VideoFrameCapturedCount();
		stats.capturedFrames = totalCapturedFrames;
		stats.rendererCapturedFrames =
			m_rendererFrameBaselineValid &&
			totalCapturedFrames >= m_rendererStartCapturedFrameCount
			? totalCapturedFrames - m_rendererStartCapturedFrameCount
			: 0;
		stats.capturedDroppedFrames = m_captureDevice->VideoFrameMissedCount();
        stats.captureDeliverySupported = m_captureDevice->GetCaptureDeliveryStats(stats.captureDelivery);
	}

	// Video conversion
	if (m_rendererVideoConversionCombo.GetCurSel() >= 0)
	{
		m_rendererVideoConversionCombo.GetLBText(m_rendererVideoConversionCombo.GetCurSel(), stats.videoConversion);
	}
	// Alpha can choose an actual native or P010 ingress path per frame. Show
	// that resolved path rather than the generic DirectShow override label.
	if (stats.isAlphaRenderer && m_videoRenderer)
	{
		CString ingress;
		if (m_videoRenderer->GetVideoIngressInfo(ingress))
			stats.videoConversion = ingress;
		else if (sameStatsTelemetryGeneration)
			stats.videoConversion = m_lastStatsData->videoConversion;
	}
	
	// Conversion performance (NEW - V210→P010 etc.)
	if (m_rendererState == RendererState::RENDERSTATE_RENDERING && m_videoRenderer)
	{
		double currentUs, avg10s, max10s;
		stats.hasConversionData = m_videoRenderer->GetConversionPerformance(currentUs, avg10s, max10s);
		if (stats.hasConversionData)
		{
			stats.currentConversionTimeUs = currentUs;
			stats.avgConversionTime10s = avg10s;
			stats.maxConversionTime10s = max10s;
		}
	}

	// Handle reset tracking
	if (stats.queueDroppedFrames < m_lastStatsData->queueDroppedFrames)
	{
		// Reset detected (dropped frame count decreased)
		stats.OnReset();
		stats.capturedFramesAtReset = stats.capturedFrames;
		*m_lastStatsData = stats;
	}
	else
	{
		// Update from last known state
		stats.lastResetTickCount = m_lastStatsData->lastResetTickCount;
		stats.capturedFramesAtReset = m_lastStatsData->capturedFramesAtReset;
		stats.framesSinceReset = stats.capturedFrames - stats.capturedFramesAtReset;
		stats.maxQueueSizeSinceReset = m_lastStatsData->maxQueueSizeSinceReset;
	}

	stats.UpdateTimeSinceReset();
	stats.UpdateMaxQueueSize();

	// PPM Correction info (NEW)
	if (m_rendererState == RendererState::RENDERSTATE_RENDERING && m_videoRenderer)
	{
		int ppmValue;
		bool hasCorrection;
		CString source;
		if (m_videoRenderer->GetPPMCorrectionInfo(ppmValue, hasCorrection, source))
		{
			stats.ppmCorrection = ppmValue;
			stats.hasPPMCorrection = hasCorrection;
			stats.ppmSource = source;
		}
	}

	// Frame rate and PPM measurement (NEW)
	if (m_videoRenderer && m_captureDeviceVideoState && m_captureDeviceVideoState->valid)
	{
		stats.theoreticalRefreshRate = theoreticalCaptureRate;
		stats.measuredRefreshRate = measuredCaptureRate > 0.0 ?
			measuredCaptureRate : theoreticalCaptureRate;
		stats.ppmDeviation = hasMeasuredCaptureRate ? measuredCapturePpm : 0;
	}

	LogMadVRPostStallResetDiagnostics(stats,
		measuredCaptureRate > 0.0 ? measuredCaptureRate :
			theoreticalCaptureRate);
	LogDroppedCounterChanges(stats);

	// Update overlay
	if (snapshotBaseline)
	{
		m_statsBaseline = stats;
		m_outputBaseline = {};
		DebugLog::Log("OSD playback statistics reset: capture_missed=%llu renderer_dropped=%llu overflow=%llu recovery=%llu submit_gaps=%llu two_refresh=%llu repeats=%llu reason=live-warmup-complete",
			stats.capturedDroppedFrames, stats.queueDroppedFrames, stats.overflowDrops,
			stats.recoveryDrops, stats.longSubmissions, stats.twoRefresh, stats.repeatPresents);
	}
	// Preserve raw data for monitoring and diagnostics, including while hidden.
	StatsData displayed = stats;
	displayed.playbackPhase = m_osdPlaybackSession.CurrentPhase();
	if (displayed.playbackPhase == OsdPlaybackSession::Phase::Counting)
		displayed.Subtract(m_statsBaseline);
	const bool resetOutput = resetCounters && !snapshotBaseline &&
		displayed.playbackPhase == OsdPlaybackSession::Phase::Counting;
	if (resetOutput)
		m_osdPlaybackSession.ResetElapsed(statsTick);
	displayed.playbackSeconds = m_osdPlaybackSession.ElapsedSeconds(statsTick);

    // Keep the last valid strings for display only. The live observation
    // and the correction state retain their original validity and values.
    auto& lastObservation = m_lastOsdObservation;
    constexpr uint64_t observationHoldMs = StatsData::BriefGapMs;
    const bool observationContextValid = displayed.isAlphaRenderer && presentedLiveFrame &&
        displayed.playbackPhase == OsdPlaybackSession::Phase::Counting &&
        !snapshotBaseline && displayed.displayCounters.cutoff;
    if (!observationContextValid || lastObservation.window != displayWindow ||
        lastObservation.rendererGeneration != m_transitionGeneration ||
        lastObservation.cutoff != displayed.displayCounters.cutoff ||
        !(lastObservation.cadenceContract == cadenceContract))
        lastObservation = {};
    if (observationContextValid)
    {
        const auto mode = displayed.observedPresentMode;
        if (mode)
        {
            if (mode != lastObservation.mode || lastObservation.generation != driftSample.generation ||
                lastObservation.epoch != driftSample.epoch || lastObservation.revision != driftSample.revision ||
                lastObservation.viewport != driftSample.viewport || lastObservation.chain != driftSample.chain ||
                lastObservation.monitor != driftSample.monitor)
                lastObservation = {};
            lastObservation.generation = driftSample.generation;
            lastObservation.epoch = driftSample.epoch;
            lastObservation.revision = driftSample.revision;
            lastObservation.viewport = driftSample.viewport;
            lastObservation.chain = driftSample.chain;
            lastObservation.monitor = driftSample.monitor;
            lastObservation.window = displayWindow;
            lastObservation.rendererGeneration = m_transitionGeneration;
            lastObservation.cutoff = displayed.displayCounters.cutoff;
            lastObservation.cadenceContract = cadenceContract;
            lastObservation.modeTick = statsTick;
            lastObservation.mode = mode;
        }
        else if (lastObservation.mode && statsTick - lastObservation.modeTick <= observationHoldMs)
            displayed.lastObservedPresentMode = lastObservation.mode;

        if (lastObservation.mode)
            displayed.UpdateFrameHistory(lastObservation.frame,statsTick,mode ? driftSample.hz : 0);

        if (lastObservation.mode == 3)
            displayed.UpdateTimingHistory(lastObservation.timing,statsTick,
                m_cadenceIntervalEstimate.RecoveringTrend() || m_cadenceIntervalEstimate.HoldingMeasurements());
    }
    // Keep the clock, last-observation cache and correction decisions on
    // session counts. Only the final displayed outcome rows are relative.
    if (resetOutput)
        DebugLog::Log("OSD output counters reset: reason=manual cutoff=%lld elapsed_s=%llu trend_s=%.3f origin_ms=%.4f",
            displayed.displayCounters.cutoff, displayed.playbackSeconds,
            m_cadenceIntervalEstimate.TrendSeconds(), m_osdClockOffset.OriginMs());
    if (displayed.playbackPhase == OsdPlaybackSession::Phase::Counting)
        m_outputBaseline.Apply(displayed, displayed.displayCounters, resetOutput, &displayed.filmCadence);
    const auto split = displayed.OutputByCause();
    const bool outputChanged = split.plannedDrops != m_lastLoggedOutput.plannedDrops ||
        split.unplannedDrops != m_lastLoggedOutput.unplannedDrops ||
        split.plannedRepeats != m_lastLoggedOutput.plannedRepeats ||
        split.unplannedRepeats != m_lastLoggedOutput.unplannedRepeats ||
        displayed.filmCadence.extraRefreshes != m_lastLoggedExtraRefreshes;
    if (displayed.hasPlaybackCounters && displayed.playbackPhase == OsdPlaybackSession::Phase::Counting &&
        (snapshotBaseline || resetOutput || outputChanged || !m_lastDisplayCountLogTick ||
            statsTick - m_lastDisplayCountLogTick >= (DebugLog::IsEnhancedLoggingEnabled() ? 5000 : 60000)))
    {
        m_lastDisplayCountLogTick = statsTick;
        m_lastLoggedOutput = split;
        m_lastLoggedExtraRefreshes = displayed.filmCadence.extraRefreshes;
        const auto output = displayed.OutputFrames();
        const auto& d = displayed.displayCounters;
        DebugLog::Log("OSD output counts: cutoff=%lld first_qpc=%lld last_qpc=%lld shown=%llu discarded=%llu held=%llu repeated_presents=%llu intervals=%llu gaps=%llu fresh=%d error=%u dxgi_held=%llu vp_drops=%llu vp_repeats=%llu dropped=%llu repeated=%llu coverage=%s planned_drops=%llu planned_repeats=%llu unplanned_drops=%llu unplanned_repeats=%llu film_intervals=%llu extra_refreshes=%llu film_valid=%d",
            d.cutoff, d.firstPresent, d.lastPresent, d.displayed, d.discarded, d.held, d.repeated,
            d.intervals, d.gaps, int(d.fresh), d.error, d.dxgiHeld, displayed.queueDroppedFrames,
            displayed.repeatPresents, output.dropped, output.repeated,
            output.coverage == OutputTotals::Coverage::Observed ? "observed" :
            output.coverage == OutputTotals::Coverage::Partial ? "partial" : "vp",
            split.plannedDrops, split.plannedRepeats, split.unplannedDrops, split.unplannedRepeats,
            displayed.filmCadence.intervals, displayed.filmCadence.extraRefreshes,
            int(displayed.HasFilmIntervals()));
    }
	m_statsOverlay->UpdateStats(displayed);
	if (nativeOverlay)
	{
		std::vector<uint8_t> pixels;
		int width = 0;
		int height = 0;
		int stride = 0;
		if (m_statsOverlay->RenderBgra(pixels, width, height, stride))
		{
			m_videoRenderer->SetNativeStatsOverlay(
				pixels.data(), pixels.size(), width, height, stride);
			if (cadenceLogTick == m_lastCadenceIntervalLogTick)
			{
				if (displayed.isAlphaRenderer)
				{
					CString drift, correction;
					displayed.FormatClockRows(drift, correction);
					DebugLog::Log("OSD timing: queue=%zu/%zu delay_ms=%.3f present_ms=%.3f clock='%S' correction='%S'",
						displayed.rawQueueSize, displayed.maxQueueSize,
						displayed.presentationTargetTimingKnown ? displayed.captureToPresentationTargetMs : -1.0,
						displayed.presentationTargetTimingKnown ? displayed.presentationTargetLeadMs : -1.0,
						drift.GetString(), correction.GetString());
					if (displayed.enhancedLogging)
					{
						const auto& timing = displayed.processingPerformance;
						const auto logCost = [&](const char* kind, const RendererProcessingPerformance::Cost& cost, uint64_t count) {
							const bool valid = timing.available && count;
							DebugLog::Log("OSD processing: stage=%s window_ms=%llu calls=%llu available=%d cpu_avg_ms=%.3f off_cpu_avg_ms=%.3f wall_avg_ms=%.3f wall_max_ms=%.3f",
								kind, timing.windowMilliseconds, count, int(timing.available),
								valid && cost.splitAvailable ? cost.cpuAverageMs : -1.0,
								valid && cost.splitAvailable ? cost.waitAverageMs : -1.0,
								valid ? cost.wall.average : -1.0, valid ? cost.wall.peak : -1.0);
						};
						logCost("prep", timing.preparation, timing.preparationCalls);
						logCost("source", timing.sourceDraw, timing.sourceDraws);
						logCost("reuse", timing.reusedDraw, timing.reusedDraws);
						DebugLog::Log("OSD GPU span: avg_ms=%.3f max_ms=%.3f samples=%zu frames=%zu budget_ms=%.3f",
							displayed.renderLoadGpuValid ? displayed.renderLoadGpuAvgMs : -1.0,
							displayed.renderLoadGpuValid ? displayed.renderLoadGpuPeakMs : -1.0,
							displayed.renderLoadGpuFrames, displayed.renderLoadFrames, displayed.renderLoadFramePeriodMs);
					}
				}
				const auto pattern = displayed.CadenceText();
				DebugLog::Log("OSD submitted: surface='%S' monitor=%S cadence='%S' frame_samples=%u avg_ms=%.3f avg_pct=%.2f avg_left_ms=%.3f max_ms=%.3f max_pct=%.2f max_left_ms=%.3f observed_mode=%u present='%S' cost_basis=%s sync_wait_avg_ms=%.3f packet_lag_avg_ms=%.3f render_avg_ms=%.3f render_max_ms=%.3f headroom_avg_ms=%.3f headroom_worst_ms=%.3f worst_available=%d",
					displayed.surfaceMode.GetString(), monitorDeviceName.c_str(),
					(pattern.IsEmpty() ? displayed.cadenceIntervalEstimate : pattern).GetString(), displayed.headroom.frameSamples,
					displayed.headroom.OsdAverage().usedMs, displayed.headroom.OsdAverage().usedPercent,
					displayed.headroom.OsdAverage().remainingMs, displayed.headroom.OsdPeak().usedMs,
					displayed.headroom.OsdPeak().usedPercent, displayed.headroom.OsdPeak().remainingMs,
					displayed.observedPresentMode, displayed.ObservedPresentName(),
					displayed.headroom.hasSubmission ? "submit" : displayed.headroom.frameSamples ? "legacy" : "unknown",
					displayed.headroom.hasSubmission ? displayed.headroom.displayWaitAverageMs : -1.0,
					displayed.headroom.hasSubmission ? displayed.headroom.packetLagAverageMs : -1.0,
					displayed.headroom.average.usedMs, displayed.headroom.peak.usedMs,
					displayed.headroom.average.remainingMs, displayed.headroom.worstRemainingMs,
					int(displayed.headroom.hasWorstRemaining));
			}
		}
	}
	if (nativeSweepBanner)
	{
		std::vector<uint8_t> pixels;
		int width = 0;
		int height = 0;
		int stride = 0;
		const size_t summaryItemsPerPage = 3;
		const size_t summaryPage = m_activeOutputSweepSummaryVisible &&
			m_activeOutputSweepSummaryStartedTick != 0 ?
			static_cast<size_t>((GetTickCount64() -
				m_activeOutputSweepSummaryStartedTick) / 6000) : 0;
		const bool rendered = m_activeOutputSweepSummaryVisible ?
			m_statsOverlay->RenderSweepSummaryBgra(m_activeOutputSweepResults,
				summaryPage, summaryItemsPerPage, pixels, width, height, stride) :
			m_statsOverlay->RenderSweepBannerBgra(m_activeOutputSweepStatus,
				m_activeOutputSweepAwaitingLiveFrame || m_activeOutputSweepRestorePending ?
					SweepBannerState::Testing : m_activeOutputSweepBannerState,
				pixels, width, height, stride);
		if (rendered)
		{
			m_videoRenderer->SetNativeSweepOverlay(
				pixels.data(), pixels.size(), width, height, stride);
		}
	}

	// Save current stats for next update
	*m_lastStatsData = stats;
	m_lastStatsTelemetryRenderer = statsRenderer;
	m_lastStatsTelemetryGeneration = m_transitionGeneration;
}


void CVideoProcessorDlg::LogMadVRPostStallResetDiagnostics(
	const StatsData& stats, double measuredCaptureRateHz)
{
	const bool activeMadVR = m_rendererState ==
		RendererState::RENDERSTATE_RENDERING && m_videoRenderer &&
		m_activeRendererIsDirectShow &&
		m_activeRendererName.Find(TEXT("madVR")) >= 0;
	if (!activeMadVR)
	{
		m_madVRPostStallResetAdvisor.Reset();
		m_madVRLastObservedDeliveryEpoch = 0;
		m_madVRLastMaximumSuccessfulDeliveryUs = 0;
		return;
	}

	RendererLivenessSnapshot liveness;
	if (!m_videoRenderer->GetLivenessSnapshot(liveness) ||
		!liveness.supported)
	{
		m_madVRPostStallResetAdvisor.Reset();
		m_madVRLastObservedDeliveryEpoch = 0;
		m_madVRLastMaximumSuccessfulDeliveryUs = 0;
		return;
	}

	if (liveness.queueEpoch != m_madVRLastObservedDeliveryEpoch)
	{
		m_madVRLastObservedDeliveryEpoch = liveness.queueEpoch;
		m_madVRLastMaximumSuccessfulDeliveryUs = 0;
	}
	const bool materialStall =
		liveness.maximumSuccessfulDeliveryDurationUs >=
			PostStallResetAdvisor::MATERIAL_STALL_MS * 1000ULL &&
		liveness.maximumSuccessfulDeliveryDurationUs >
			m_madVRLastMaximumSuccessfulDeliveryUs;
	m_madVRLastMaximumSuccessfulDeliveryUs = std::max(
		m_madVRLastMaximumSuccessfulDeliveryUs,
		liveness.maximumSuccessfulDeliveryDurationUs);

	const uint64_t nowTick = GetTickCount64();
	const RendererResetCoordinator::Diagnostics resetDiagnostics =
		m_rendererResetCoordinator ?
			m_rendererResetCoordinator->GetDiagnostics() :
			RendererResetCoordinator::Diagnostics{};
	const bool existingAutoResetPending = resetDiagnostics.hasPending ||
		resetDiagnostics.selectionPrepared || resetDiagnostics.operationActive ||
		resetDiagnostics.completionPending;
	PostStallResetObservation observation;
	observation.renderer = PostStallRendererKind::MadVR;
	observation.nowTick = nowTick;
	observation.generation = m_transitionGeneration;
	observation.outputReady = liveness.active &&
		liveness.currentEpochDeliverySuccessCount > 0;
	observation.rendererQuiet = !m_rendererConstructionActive &&
		!m_rendererRetirementPending && !m_rendererResetTransitionActive &&
		!m_outputReadinessGraphReprimeActive && !liveness.resetInProgress &&
		!existingAutoResetPending;
	observation.materialStall = materialStall;
	observation.queueDepth = stats.currentQueueSize;
	observation.healthyQueueDepth = liveness.deliveryReserveFrames;
	observation.framePeriodMs = measuredCaptureRateHz >= 10.0 ?
		1000.0 / measuredCaptureRateHz : 0.0;
	observation.oldestQueuedAgeMs = static_cast<double>(
		liveness.oldestRetainedSourceBufferAgeMs);
	observation.scheduledLatencyKnown = stats.scheduledLatencyKnown;
	observation.scheduledLatencyMs = stats.scheduledLatencyMs;
	const PostStallResetDecision decision =
		m_madVRPostStallResetAdvisor.Observe(observation);
	if (!decision.shouldLog)
		return;

	const uint64_t lastSuccessAgeMs = liveness.lastDeliverySuccessTick != 0 &&
		nowTick >= liveness.lastDeliverySuccessTick ?
		nowTick - liveness.lastDeliverySuccessTick : 0;
	const char* const logPrefix = decision.resetShouldOccur ?
		"Post-stall reset should occur" : "Post-stall reset telemetry";
	DebugLog::Log(
		"%s: renderer=madVR action=diagnostic-only state=%s reason=%s transition_generation=%u queue_epoch=%llu output_ready=%d quiet=%d auto_reset_pending=%d pending_reason=%s material_stall=%d since_stall_ms=%llu observations=%u raw_queue=%zu converted_queue=%zu queue_total=%zu/%zu reserve=%zu oldest_ms=%.2f delivery_in_progress=%d last_delivery_success_age_ms=%llu max_delivery_ms=%.3f scheduled_known=%d vp_internal_ms=%.2f pts_lead_ms=%.2f scheduled_latency_ms=%.2f frame_period_ms=%.3f scheduled_frames=%.3f baseline_frames=%.3f delta_frames=%.3f madvr_queue=unobservable",
		logPrefix,
		PostStallResetDiagnosticStateText(decision.state),
		decision.reason,
		m_transitionGeneration,
		static_cast<unsigned long long>(liveness.queueEpoch),
		observation.outputReady ? 1 : 0,
		observation.rendererQuiet ? 1 : 0,
		existingAutoResetPending ? 1 : 0,
		CStringA(ToString(resetDiagnostics.pendingReason)).GetString(),
		materialStall ? 1 : 0,
		static_cast<unsigned long long>(
			decision.millisecondsSinceMaterialStall),
		decision.persistentBadObservations,
		liveness.rawQueueDepth,
		liveness.convertedQueueDepth,
		stats.currentQueueSize,
		liveness.queueCapacity,
		liveness.deliveryReserveFrames,
		observation.oldestQueuedAgeMs,
		liveness.deliveryInProgress ? 1 : 0,
		static_cast<unsigned long long>(lastSuccessAgeMs),
		static_cast<double>(liveness.maximumSuccessfulDeliveryDurationUs) /
			1000.0,
		observation.scheduledLatencyKnown ? 1 : 0,
		stats.vpInternalLatencyMs,
		stats.dsScheduleLeadMs,
		stats.scheduledLatencyMs,
		observation.framePeriodMs,
		decision.normalizedScheduledLatencyFrames,
		decision.baselineScheduledLatencyFrames,
		decision.scheduledLatencyDeltaFrames);
}


void CVideoProcessorDlg::LogDroppedCounterChanges(const StatsData& stats)
{
	if (m_rendererState != RendererState::RENDERSTATE_RENDERING ||
		!m_videoRenderer)
	{
		m_dropDiagnosticRenderer = nullptr;
		m_dropDiagnosticInitialized = false;
		return;
	}

	const bool rendererChanged =
		!m_dropDiagnosticInitialized ||
		m_dropDiagnosticRenderer != m_videoRenderer.get();
	if (rendererChanged)
	{
		DebugLog::Log(
			"OSD dropped counters: event=baseline renderer=%s capture_missed=%llu renderer_dropped=%llu queue=%zu/%zu cadence_drops=%llu cadence_repeats=%llu",
			stats.isAlphaRenderer ? "Alpha" : "DirectShow",
			static_cast<unsigned long long>(stats.capturedDroppedFrames),
			static_cast<unsigned long long>(stats.queueDroppedFrames),
			stats.rawQueueSize + stats.convertedQueueSize,
			stats.maxQueueSize,
			static_cast<unsigned long long>(
				stats.sceneDetectCorrectionDrops),
			static_cast<unsigned long long>(
				stats.sceneDetectCorrectionRepeats));
		m_dropDiagnosticRenderer = m_videoRenderer.get();
		m_dropDiagnosticInitialized = true;
		m_lastLoggedCaptureMissed = stats.capturedDroppedFrames;
		m_lastLoggedRendererDropped = stats.queueDroppedFrames;
		return;
	}

	if (stats.capturedDroppedFrames == m_lastLoggedCaptureMissed &&
		stats.queueDroppedFrames == m_lastLoggedRendererDropped)
	{
		return;
	}

	const int64_t captureDelta =
		static_cast<int64_t>(stats.capturedDroppedFrames) -
		static_cast<int64_t>(m_lastLoggedCaptureMissed);
	const int64_t rendererDelta =
		static_cast<int64_t>(stats.queueDroppedFrames) -
		static_cast<int64_t>(m_lastLoggedRendererDropped);
	DebugLog::Log(
		"OSD dropped counters: event=changed renderer=%s capture_missed=%llu capture_delta=%+lld renderer_dropped=%llu renderer_delta=%+lld queue=%zu/%zu cadence_drops=%llu cadence_repeats=%llu",
		stats.isAlphaRenderer ? "Alpha" : "DirectShow",
		static_cast<unsigned long long>(stats.capturedDroppedFrames),
		static_cast<long long>(captureDelta),
		static_cast<unsigned long long>(stats.queueDroppedFrames),
		static_cast<long long>(rendererDelta),
		stats.rawQueueSize + stats.convertedQueueSize,
		stats.maxQueueSize,
		static_cast<unsigned long long>(stats.sceneDetectCorrectionDrops),
		static_cast<unsigned long long>(stats.sceneDetectCorrectionRepeats));
	m_lastLoggedCaptureMissed = stats.capturedDroppedFrames;
	m_lastLoggedRendererDropped = stats.queueDroppedFrames;
}


RendererResetCoordinator::SubmissionReceipt
CVideoProcessorDlg::RequestRendererReset(RendererResetReason reason,
	bool requiresGraph, UINT delayMs, RendererResetOrigin origin,
	uint64_t originGeneration)
{
	RendererResetCoordinator::SubmissionReceipt receipt;
	if (!m_videoRenderer ||
		m_rendererState != RendererState::RENDERSTATE_RENDERING ||
		!m_rendererResetCoordinator)
	{
		DEBUGLOG(
			"Reset request ignored: reason=%s origin=%s "
			"origin_generation=%llu renderer is not rendering",
			CStringA(ToString(reason)).GetString(), ResetOriginName(origin),
			static_cast<unsigned long long>(originGeneration));
		return receipt;
	}

	receipt = m_rendererResetCoordinator->RequestUiWithReceipt(
		reason,
		requiresGraph ?
			RendererResetScope::Graph :
			RendererResetScope::LiveQueue,
		delayMs, 0, 0, origin, originGeneration);
	DEBUGLOG(
		"Reset request %s: renderer=%s backend=%s generation=%u "
		"request=%llu disposition=%s selected_request=%llu "
		"reason=%s origin=%s origin_generation=%llu contributors=0x%x "
		"priority=%d scope=%s selected_scope=%s delay=%ums",
		receipt.accepted ? "accepted" : "rejected",
		CStringA(m_activeRendererName).GetString(),
		m_activeRendererIsDirectShow ? "DirectShow" : "Alpha",
		m_rendererGeneration.load(std::memory_order_acquire),
		static_cast<unsigned long long>(receipt.requestSequence),
		ResetSubmissionDispositionName(receipt.disposition),
		static_cast<unsigned long long>(receipt.selectedSequence),
		CStringA(ToString(reason)).GetString(),
		ResetOriginName(origin),
		static_cast<unsigned long long>(originGeneration),
		static_cast<unsigned int>(receipt.selectedOriginContributors),
		RendererResetPriority(reason),
		requiresGraph ? "graph" : "live-queue",
		ResetScopeName(receipt.selectedScope),
		delayMs);
	if (receipt.accepted && m_activeOutputSweepSummaryVisible &&
		!m_activeOutputSweepRunning)
	ClearActiveOutputSweepSummary("renderer-reset");
	return receipt;
}


void CVideoProcessorDlg::OnRendererQueueContractChanged(
	uint32_t rendererGeneration)
{
	PostMessage(WM_MESSAGE_RENDERER_QUEUE_CONTRACT_CHANGED, 0,
		static_cast<LPARAM>(rendererGeneration));
}


RendererQueueLaunchDesired
CVideoProcessorDlg::PublishRendererQueueLaunchDesired(
	RendererQueueLaunchBackend backend, size_t capacity,
	uint64_t profileGeneration, const char* source)
{
	const auto profileSnapshot = m_profileRuntime.GetSnapshot();
	const std::string profileName = profileSnapshot &&
		profileSnapshot->generation == profileGeneration ?
		profileSnapshot->queue.profile : std::string();
	RendererQueueLaunchDesired latest;
	if (m_queueLaunchContractModel.LatestDesired(latest) &&
		latest.key.backend == backend && latest.key.capacity == capacity)
	{
		if (latest.profileGeneration == profileGeneration)
			return latest;
		RendererQueueLaunchDesired refreshed = latest;
		refreshed.profileGeneration = profileGeneration;
		if (m_queueLaunchContractModel.PublishDesired(refreshed))
		{
			m_queueLaunchContractProfileName = profileName;
			return refreshed;
		}
		return latest;
	}

	RendererQueueLaunchDesired desired;
	desired.key.backend = backend;
	desired.key.capacity = capacity;
	desired.effectiveRevision = ++m_queueLaunchContractRevision;
	desired.profileGeneration = profileGeneration;
	if (!m_queueLaunchContractModel.PublishDesired(desired))
	{
		DebugLog::Log(
			"Renderer queue lifecycle publication rejected: source=%s backend=%s "
			"revision=%llu profile_generation=%llu capacity=%zu",
			source ? source : "unknown",
			backend == RendererQueueLaunchBackend::DirectShow ?
				"DirectShow" : "Alpha",
			static_cast<unsigned long long>(desired.effectiveRevision),
			static_cast<unsigned long long>(profileGeneration), capacity);
		if (m_queueLaunchContractModel.LatestDesired(latest))
			return latest;
	}
	else
	{
		m_queueLaunchContractProfileName = profileName;
		DebugLog::Log(
			"Renderer queue lifecycle intent published: source=%s backend=%s "
			"revision=%llu profile_generation=%llu capacity=%zu",
			source ? source : "unknown",
			backend == RendererQueueLaunchBackend::DirectShow ?
				"DirectShow" : "Alpha",
			static_cast<unsigned long long>(desired.effectiveRevision),
			static_cast<unsigned long long>(profileGeneration), capacity);
	}
	if (m_queueLaunchContractTerminalFailure)
	{
		m_queueLaunchContractTerminalFailure = false;
		if (!m_videoRenderer &&
			m_rendererState == RendererState::RENDERSTATE_FAILED)
		{
			m_rendererState = RendererState::RENDERSTATE_UNKNOWN;
			PostMessage(WM_MESSAGE_RENDERER_INTENT_READY, 0, 0);
		}
		DebugLog::Log(
			"Renderer queue terminal contract superseded: backend=%s capacity=%zu",
			backend == RendererQueueLaunchBackend::DirectShow ?
				"DirectShow" : "Alpha", capacity);
	}
	return desired;
}


void CVideoProcessorDlg::EvaluateDirectShowQueueLaunchContract(
	const char* trigger)
{
	if (!m_activeRendererIsDirectShow || !m_videoRenderer)
		return;
	const auto renderer = std::dynamic_pointer_cast<DirectShowVideoRenderer>(
		m_videoRenderer);
	if (!renderer)
		return;

	const auto evidence =
		renderer->GetFrameQueueConstructionContractSnapshot();
	if (!evidence.desiredKnown || !evidence.committed ||
		!evidence.currentCapacityKnown || !evidence.allocatorRecorded ||
		!evidence.launchRecorded || !evidence.activationRecorded)
	{
		DebugLog::Log(
			"DirectShow queue lifecycle audit deferred: trigger=%s generation=%u "
			"committed=%d allocator=%d launch=%d activation=%d current=%d",
			trigger ? trigger : "unknown",
			m_rendererGeneration.load(std::memory_order_acquire),
			evidence.committed ? 1 : 0,
			evidence.allocatorRecorded ? 1 : 0,
			evidence.launchRecorded ? 1 : 0,
			evidence.activationRecorded ? 1 : 0,
			evidence.currentCapacityKnown ? 1 : 0);
		return;
	}

	const uint32_t rendererGeneration =
		m_rendererGeneration.load(std::memory_order_acquire);
	RendererQueueLaunchDesired constructedDesired;
	constructedDesired.key.backend =
		RendererQueueLaunchBackend::DirectShow;
	constructedDesired.key.capacity = evidence.constructedCapacity;
	constructedDesired.effectiveRevision = evidence.key.contractRevision;
	constructedDesired.profileGeneration =
		evidence.constructedProfileGeneration;
	m_queueLaunchContractModel.CommitConstruction(
		rendererGeneration, constructedDesired);
	RendererQueueLaunchDesired desired;
	if (!m_queueLaunchContractModel.LatestDesired(desired) ||
		desired.key.backend != RendererQueueLaunchBackend::DirectShow)
	{
		return;
	}

	RendererQueueLaunchStableAudit audit;
	audit.rendererGeneration = rendererGeneration;
	audit.desired = desired;
	audit.constructed.backend = RendererQueueLaunchBackend::DirectShow;
	audit.constructed.capacity = evidence.constructedCapacity;
	audit.current.backend = RendererQueueLaunchBackend::DirectShow;
	audit.current.capacity = evidence.currentCapacity;
	audit.constructionSettled = !m_rendererConstructionActive &&
		m_rendererState == RendererState::RENDERSTATE_RENDERING;
	audit.resetInProgress = RendererResetOperationInProgress();
	const RendererQueueLaunchAction evaluatedAction =
		m_queueLaunchContractModel.ConsumeStableAudit(audit);
	const char* profileName = m_queueLaunchContractProfileName.empty() ?
		"(none)" : m_queueLaunchContractProfileName.c_str();
	const bool estimateUnsatisfied = evidence.downstreamEstimateKnown &&
		evidence.estimateSatisfaction ==
			DirectShowQueueConstructionContract::
				EstimateSatisfaction::Unsatisfied;
	const char* phase = evidence.recreationRequired ? "mismatch" :
		(estimateUnsatisfied ? "unsatisfied" : "active");
	const int estimateSatisfied = !evidence.downstreamEstimateKnown ? -1 :
		(evidence.estimateSatisfaction ==
			DirectShowQueueConstructionContract::EstimateSatisfaction::Satisfied ?
			1 : 0);

	if (m_queueLaunchContractCommitLoggedGeneration != rendererGeneration)
	{
		RendererQueueLaunchAuditRecord commitRecord;
		commitRecord.trigger = trigger ? trigger : "unknown";
		commitRecord.phase = "commit";
		commitRecord.backend = "DirectShow";
		commitRecord.profile = profileName;
		commitRecord.generation = rendererGeneration;
		commitRecord.profileGeneration = desired.profileGeneration;
		commitRecord.effectiveRevision = desired.effectiveRevision;
		commitRecord.desiredRevision = evidence.desired.revision;
		commitRecord.constructedRevision = evidence.key.contractRevision;
		commitRecord.desired = desired.key.capacity;
		commitRecord.retained = evidence.desired.capacity;
		commitRecord.constructed = evidence.constructedCapacity;
		commitRecord.state = "committed";
		DebugLog::Log("%s",
			FormatRendererQueueLaunchAudit(commitRecord).c_str());
		m_queueLaunchContractCommitLoggedGeneration = rendererGeneration;
	}

	RendererQueueLaunchAuditRecord record;
	record.trigger = trigger ? trigger : "unknown";
	record.phase = phase;
	record.backend = "DirectShow";
	record.profile = profileName;
	record.generation = rendererGeneration;
	record.profileGeneration = desired.profileGeneration;
	record.effectiveRevision = desired.effectiveRevision;
	record.desiredRevision = evidence.desired.revision;
	record.constructedRevision = evidence.key.contractRevision;
	record.desired = desired.key.capacity;
	record.retained = evidence.desired.capacity;
	record.constructed = evidence.constructedCapacity;
	record.current = evidence.currentCapacity;
	record.allocatorRequested = evidence.allocatorRequested;
	record.allocatorActual = evidence.allocatorActual;
	record.prime = evidence.primeTarget;
	record.reservoir = evidence.reservoirFrames;
	if (evidence.downstreamEstimateKnown)
		record.downstreamEstimate = evidence.downstreamEstimateFrames;
	record.estimateKnown = evidence.downstreamEstimateKnown ? 1 : 0;
	record.estimateSatisfied = estimateSatisfied;
	record.state = evidence.recreationRequired ? "stale-contract" :
		(estimateUnsatisfied ? "estimate-unsatisfied" : "consistent");
	record.settled = audit.constructionSettled ? 1 : 0;
	record.reset = audit.resetInProgress ? 1 : 0;
	record.action = static_cast<int>(evaluatedAction.type);
	DebugLog::Log("%s", FormatRendererQueueLaunchAudit(record).c_str());

	if (evaluatedAction.type ==
		RendererQueueLaunchActionType::RequestCoveredRecreation)
	{
		// Re-read immediately before dispatch so a newer or reverted intent can
		// cancel the pending action without creating an obsolete successor.
		const RendererQueueLaunchAction pending =
			m_queueLaunchContractModel.PendingAction();
		if (pending.type !=
			RendererQueueLaunchActionType::RequestCoveredRecreation ||
			pending.rendererGeneration != rendererGeneration)
		{
			return;
		}
		if (m_rendererFullscreenCheck.GetCheck() &&
			m_fullScreenVideoWindow &&
			IsWindow(m_fullScreenVideoWindow->GetHWND()))
		{
			m_preserveFullscreenHostForProfileRestart = true;
		}
		DebugLog::Log(
			"DirectShow queue lifecycle action: generation=%u desired=%zu "
			"constructed=%zu current=%zu action=covered-full-recreation",
			rendererGeneration, pending.desired.key.capacity,
			pending.constructed.capacity, pending.current.capacity);
		m_postRendererStartRequiresGraph = false;
		m_wantToRestartRenderer = true;
	}
	else if (evaluatedAction.type == RendererQueueLaunchActionType::FailCovered)
	{
		const RendererQueueLaunchAction pending =
			m_queueLaunchContractModel.PendingAction();
		if (pending.type != RendererQueueLaunchActionType::FailCovered ||
			pending.rendererGeneration != rendererGeneration)
		{
			return;
		}
		m_queueLaunchContractTerminalFailure = true;
		PauseRendererIngress();
		m_windowedVideoWindow.ShowLogo(true);
		if (m_rendererFullscreenCheck.GetCheck() &&
			m_fullScreenVideoWindow &&
			IsWindow(m_fullScreenVideoWindow->GetHWND()))
		{
			m_preserveFullscreenHostForProfileRestart = true;
		}
		m_rendererStateText.SetWindowText(TEXT("Queue contract failed"));
		m_windowedVideoWindow.SetWindowText(
			TEXT("DirectShow queue construction did not match the selected capacity. Use Restart Renderer to retry."));
		m_rendererRestartButton.EnableWindow(true);
		m_postRendererStartRequiresGraph = false;
		m_wantToRestartRenderer = true;
		DebugLog::Log(
			"DirectShow queue lifecycle action: generation=%u desired=%zu "
			"constructed=%zu current=%zu action=terminal-covered-failure",
			rendererGeneration, pending.desired.key.capacity,
			pending.constructed.capacity, pending.current.capacity);
	}
}


bool CVideoProcessorDlg::RendererResetOperationInProgress() const
{
	if (!m_rendererResetCoordinator)
		return false;
	return m_rendererResetCoordinator->RequiresLifecycleDeferral();
}


void CVideoProcessorDlg::CompleteRendererResetOperation()
{
	PumpRendererResetMailbox();
	EvaluateDirectShowQueueLaunchContract("reset-completion");
	if (m_wantToRestartRenderer)
		PostMessage(WM_MESSAGE_RENDERER_INTENT_READY, 0, 0);
}


void CVideoProcessorDlg::MonitorQueueHealth(size_t rawQueueSize,
	size_t convertedQueueSize, size_t queueMaxSize, uint64_t droppedFrames)
{
	m_lastQueueSize = rawQueueSize + convertedQueueSize;
	m_lastDroppedFrames = droppedFrames;

	if (queueMaxSize == 0 || !GetRendererVideoFrameUseQueue() || !m_videoRenderer ||
		m_rendererState != RendererState::RENDERSTATE_RENDERING)
	{
		m_consecutiveFullSeconds = 0;
		m_consecutiveStuckSeconds = 0;
		return;
	}

	// Raw and converted queues each have their own capacity. Do not use the
	// combined UI total here: 12 raw + 12 converted is not a 24/32 overflow.
	const size_t highWaterPercent =
		static_cast<size_t>(m_queueResetHighWaterPercent);
	const bool highWater = rawQueueSize * 100 >= queueMaxSize * highWaterPercent ||
		convertedQueueSize * 100 >= queueMaxSize * highWaterPercent;
	const ULONGLONG now = GetTickCount64();
	const bool atCapacity =
		rawQueueSize >= queueMaxSize ||
		convertedQueueSize >= queueMaxSize;
	RendererLivenessSnapshot liveness;
	const bool hasLiveness =
		m_videoRenderer->GetLivenessSnapshot(liveness);
	const auto ageMs = [now](uint64_t tick) -> ULONGLONG
	{
		return tick == 0 || tick > now ?
			(std::numeric_limits<ULONGLONG>::max)() : now - tick;
	};
	const bool autoReset =
		m_rendererResetAutoCheck.GetCheck() == BST_CHECKED;
	const size_t sustainedSeconds =
		static_cast<size_t>(std::max(3, m_queueResetDelaySeconds));
	const ULONGLONG stallThresholdMs =
		static_cast<ULONGLONG>(sustainedSeconds) * 1000;

	if (m_directShowGraphRecoveryAwaitingHealth &&
		(m_directShowGraphRecoveryGeneration !=
			m_rendererGeneration.load(std::memory_order_acquire) ||
		 (hasLiveness &&
			liveness.queueEpoch != m_directShowGraphRecoveryEpoch)))
	{
		DebugLog::Log(
			"DirectShow graph recovery health proof discarded: "
			"expected_generation=%u current_generation=%u "
			"expected_epoch=%llu current_epoch=%llu liveness=%d",
			m_directShowGraphRecoveryGeneration,
			m_rendererGeneration.load(std::memory_order_acquire),
			static_cast<unsigned long long>(
				m_directShowGraphRecoveryEpoch),
			static_cast<unsigned long long>(liveness.queueEpoch),
			hasLiveness ? 1 : 0);
		m_directShowGraphRecoveryAwaitingHealth = false;
		m_directShowGraphRecoveryWasRetarget = false;
	}

	const bool recoveryDeliveryHealthy =
		hasLiveness && HasRecentCurrentEpochDelivery(liveness, now, 500) &&
		(!liveness.deliveryInProgress ||
		 ageMs(liveness.lastDeliveryStartTick) < 500);
	if (m_directShowGraphRecoveryAwaitingHealth &&
		recoveryDeliveryHealthy &&
		now - m_directShowGraphRecoveryStartedTick >= 2000)
	{
		DebugLog::Log(
			"DirectShow graph recovery proved healthy: generation=%u "
			"epoch=%llu elapsed_ms=%llu deliveries=%llu",
			m_directShowGraphRecoveryGeneration,
			static_cast<unsigned long long>(
				m_directShowGraphRecoveryEpoch),
			static_cast<unsigned long long>(
				now - m_directShowGraphRecoveryStartedTick),
			static_cast<unsigned long long>(
				liveness.currentEpochDeliverySuccessCount));
		m_directShowGraphRecoveryAwaitingHealth = false;
		m_directShowGraphRecoveryWasRetarget = false;
	}

	// Retarget health cannot depend on fresh capture ingress. Once converted
	// queues fill behind an opaque madVR Receive call, backpressure correctly
	// stops capture admission and the generic steady-state predicate no longer
	// has "input advancing" evidence. A retarget must instead prove current-
	// epoch delivery within a bounded transition window.
	const bool retargetReceiveStall =
		m_directShowGraphRecoveryAwaitingHealth &&
		m_directShowGraphRecoveryWasRetarget &&
		hasLiveness && IsPostRetargetReceiveStall(
			liveness, now, m_directShowGraphRecoveryStartedTick);
	if (retargetReceiveStall && !m_directShowRecoveryRebuildRequested)
	{
		uint64_t captureSequence =
			m_appliedCaptureVideoStateNotificationSequence;
		if (captureSequence == 0 && m_rendererIngressState)
			captureSequence = m_rendererIngressState->LatestCaptureSequence();
		m_directShowRecoveryRebuildRequested = true;
		m_directShowGraphRecoveryAwaitingHealth = false;
		m_directShowGraphRecoveryWasRetarget = false;
		m_directShowRecoveryRecreationAttempted = true;
		m_directShowRecoveryRecreationCaptureSequence = captureSequence;
		m_nextRendererIsRecoveryRecreation = true;
		DebugLog::Log(
			"Fullscreen retarget health timeout: generation=%u epoch=%llu "
			"capture_sequence=%llu blocked_ms=%llu deliveries=%llu "
			"raw=%zu/%zu converted=%zu/%zu "
			"old=%p new=%p direction=%s action=full-renderer-recreation",
			m_rendererGeneration.load(std::memory_order_acquire),
			static_cast<unsigned long long>(liveness.queueEpoch),
			static_cast<unsigned long long>(captureSequence),
			static_cast<unsigned long long>(
				ageMs(liveness.lastDeliveryStartTick)),
			static_cast<unsigned long long>(
				liveness.currentEpochDeliverySuccessCount),
			rawQueueSize, queueMaxSize,
			convertedQueueSize, queueMaxSize,
			m_fullscreenRetargetPreviousTargetHwnd,
			m_fullscreenRetargetTargetHwnd,
			m_fullscreenRetargetExiting ? "exit" : "enter");
		m_postRendererStartRequiresGraph = false;
		m_wantToRestartRenderer = true;
		UpdateState();
		return;
	}

	if (!highWater)
	{
		m_consecutiveFullSeconds = 0;
		m_consecutiveStuckSeconds = 0;
		m_queuePressureRecoveryRequested = false;
		m_queueCapacityRecoveryRequested = false;
		return;
	}

	if (m_consecutiveFullSeconds <
		(std::numeric_limits<size_t>::max)())
		++m_consecutiveFullSeconds;
	// Alpha uses the UI value as its hard queue cap. Treat any reported excess
	// as a recovery condition in case a future queue-path regression violates
	// that invariant. DirectShow keeps its liveness-based recovery below because
	// its downstream queues are not directly observable.
	const bool alphaQueueOverflowRequiresRecovery =
		AlphaQueueOverflowRequiresRecovery(
			!m_activeRendererIsDirectShow,
			rawQueueSize, convertedQueueSize, queueMaxSize);
	if (autoReset && alphaQueueOverflowRequiresRecovery)
	{
		DEBUGLOG(
			"Alpha queue overflow recovery: raw=%zu/%zu converted=%zu/%zu; requesting live-queue reset",
			rawQueueSize, queueMaxSize,
			convertedQueueSize, queueMaxSize);
		RequestRendererReset(RendererResetReason::QueuePressure, false, 0);
		return;
	}

	// A full VP queue is normal backpressure when madVR's independently
	// configurable CPU/GPU queues are full. It is not, by itself, a failure.
	// Escalate only after input is still arriving and downstream delivery has
	// made no progress for the configured sustained-stall interval.
	const bool postResetDeliveryDeadlock =
		m_directShowGraphRecoveryAwaitingHealth &&
		hasLiveness && IsSustainedDirectShowDeliveryStall(
			liveness, now, atCapacity, stallThresholdMs);
	if (autoReset && m_activeRendererIsDirectShow &&
		postResetDeliveryDeadlock)
	{
		if (!m_directShowRecoveryRebuildRequested)
		{
			uint64_t captureSequence =
				m_appliedCaptureVideoStateNotificationSequence;
			if (captureSequence == 0 && m_rendererIngressState)
				captureSequence = m_rendererIngressState->LatestCaptureSequence();
			if (m_directShowRecoveryRecreationAttempted &&
				captureSequence ==
					m_directShowRecoveryRecreationCaptureSequence)
			{
				m_directShowRecoveryRebuildRequested = true;
				DebugLog::Log(
					"DirectShow recovery recreation suppressed: generation=%u "
					"epoch=%llu capture_sequence=%llu "
					"reason=already-attempted-for-capture-state",
					m_directShowGraphRecoveryGeneration,
					static_cast<unsigned long long>(
						m_directShowGraphRecoveryEpoch),
					static_cast<unsigned long long>(captureSequence));
				return;
			}
			m_directShowRecoveryRebuildRequested = true;
			m_directShowRecoveryRecreationAttempted = true;
			m_directShowRecoveryRecreationCaptureSequence = captureSequence;
			m_nextRendererIsRecoveryRecreation = true;
			DebugLog::Log(
				"DirectShow in-place recovery failed; requesting one full "
				"renderer recreation: generation=%u epoch=%llu "
				"capture_sequence=%llu raw=%zu/%zu converted=%zu/%zu deliveries=%llu "
				"blocked_ms=%llu",
				m_directShowGraphRecoveryGeneration,
				static_cast<unsigned long long>(
					m_directShowGraphRecoveryEpoch),
				static_cast<unsigned long long>(captureSequence),
				rawQueueSize, queueMaxSize,
				convertedQueueSize, queueMaxSize,
				static_cast<unsigned long long>(
					liveness.currentEpochDeliverySuccessCount),
				static_cast<unsigned long long>(
					ageMs(liveness.lastDeliveryStartTick)));
			m_postRendererStartRequiresGraph = false;
			m_wantToRestartRenderer = true;
			UpdateState();
		}
		return;
	}
	const bool provenDirectShowStall =
		m_activeRendererIsDirectShow && hasLiveness &&
		IsSustainedDirectShowDeliveryStall(
			liveness, now, atCapacity, stallThresholdMs);

	if (provenDirectShowStall)
	{
		if (m_consecutiveStuckSeconds <
			(std::numeric_limits<size_t>::max)())
			++m_consecutiveStuckSeconds;
	}
	else
	{
		m_consecutiveStuckSeconds = 0;
	}

	const DWORD tick = GetTickCount();
	if (m_lastQueueHealthDiagnostic == 0 ||
		tick - m_lastQueueHealthDiagnostic >= 5000)
	{
		m_lastQueueHealthDiagnostic = tick;
		if (hasLiveness)
			LogLivenessSnapshot(
				liveness, rawQueueSize, convertedQueueSize, queueMaxSize,
				provenDirectShowStall ? "proven-stall" : "high-water");
		else
			DbgLog((LOG_TRACE, 1,
				TEXT("Queue high-water diagnostic (%zu/%zu raw, %zu/%zu "
					"converted, consecutive=%zu, auto_reset=%d, "
					"liveness=unavailable)"),
				rawQueueSize, queueMaxSize,
				convertedQueueSize, queueMaxSize,
				m_consecutiveFullSeconds, autoReset ? 1 : 0));
	}

	const bool recoveryCooldownComplete =
		m_lastLivenessRecoveryTick == 0 ||
		now - m_lastLivenessRecoveryTick >= 30000;
	if (autoReset &&
		provenDirectShowStall &&
		m_consecutiveStuckSeconds > 0 &&
		recoveryCooldownComplete)
	{
		DEBUGLOG(
			"Critical liveness recovery requested: raw=%zu/%zu "
			"converted=%zu/%zu stuck_seconds=%zu "
			"delivery_in_progress=%d last_delivery_success_age=%llums",
			rawQueueSize, queueMaxSize,
			convertedQueueSize, queueMaxSize,
			m_consecutiveStuckSeconds,
			liveness.deliveryInProgress ? 1 : 0,
			static_cast<unsigned long long>(
				ageMs(liveness.lastDeliverySuccessTick)));
		m_consecutiveStuckSeconds = 0;
		RequestRendererReset(
			RendererResetReason::LivenessRecovery, true, 0);
		return;
	}
}


void CVideoProcessorDlg::LogLivenessSnapshot(
	const RendererLivenessSnapshot& snapshot,
	size_t rawQueueSize,
	size_t convertedQueueSize,
	size_t queueMaxSize,
	const char* trigger)
{
	const ULONGLONG now = GetTickCount64();
	const auto ageMs = [now](uint64_t tick) -> unsigned long long
	{
		return static_cast<unsigned long long>(
			tick == 0 || tick > now ?
				(std::numeric_limits<ULONGLONG>::max)() : now - tick);
	};
	const uint64_t graphRequest =
		m_activeGraphRequestId.load(std::memory_order_acquire);
	const ULONGLONG graphStarted =
		m_activeGraphRequestStartedTick.load(std::memory_order_acquire);
	DebugLog::Log(
		"Liveness snapshot: trigger=%s renderer=%S generation=%u "
		"queue=%zu/%zu+%zu/%zu buffering=%d epoch=%llu "
		"ui_message_age=%llums ui_paint_age=%llums "
		"capture_thread=%u input=%llu input_age=%llums "
		"conversion_thread=%u converted=%llu conversion_age=%llums "
		"delivery_thread=%u dequeued=%llu dequeue_age=%llums "
		"deliver_attempts=%llu deliver_success=%llu "
		"deliver_start_age=%llums deliver_success_age=%llums "
		"delivery_lock_owner=%s reset_lock_owner=%s "
		"graph_request=%llu graph_age=%llums",
		trigger ? trigger : "periodic",
		static_cast<LPCTSTR>(m_activeRendererName),
		m_rendererGeneration.load(std::memory_order_acquire),
		rawQueueSize, queueMaxSize,
		convertedQueueSize, queueMaxSize,
		snapshot.buffering ? 1 : 0,
		static_cast<unsigned long long>(snapshot.queueEpoch),
		ageMs(m_lastUiMessageTick.load(std::memory_order_acquire)),
		ageMs(m_lastUiPaintTick.load(std::memory_order_acquire)),
		snapshot.captureThreadId,
		static_cast<unsigned long long>(snapshot.inputCount),
		ageMs(snapshot.lastInputTick),
		snapshot.conversionThreadId,
		static_cast<unsigned long long>(snapshot.conversionCount),
		ageMs(snapshot.lastConversionTick),
		snapshot.deliveryThreadId,
		static_cast<unsigned long long>(snapshot.dequeueCount),
		ageMs(snapshot.lastDequeueTick),
		static_cast<unsigned long long>(snapshot.deliveryAttemptCount),
		static_cast<unsigned long long>(snapshot.deliverySuccessCount),
		ageMs(snapshot.lastDeliveryStartTick),
		ageMs(snapshot.lastDeliverySuccessTick),
		snapshot.deliveryInProgress ? "delivery-thread" : "none",
		snapshot.resetInProgress ? "reset-thread" : "none",
		static_cast<unsigned long long>(graphRequest),
		graphStarted ? ageMs(graphStarted) : 0);
}


void CVideoProcessorDlg::LivenessWatchdogWorker()
{
	ULONGLONG lastAlertTick = 0;
	while (m_livenessWatchdogStopEvent &&
		WaitForSingleObject(m_livenessWatchdogStopEvent, 1000) ==
			WAIT_TIMEOUT)
	{
		const ULONGLONG now = GetTickCount64();
		const ULONGLONG lastMessage =
			m_lastUiMessageTick.load(std::memory_order_acquire);
		const ULONGLONG messageAge =
			lastMessage == 0 || lastMessage > now ?
				0 : now - lastMessage;
		if (messageAge < 3000 ||
			(lastAlertTick != 0 && now - lastAlertTick < 5000))
		{
			continue;
		}

		if (!m_rendererIngressState->IsAdmitting())
			continue;
		const std::shared_ptr<IVideoRenderer> renderer =
			std::atomic_load_explicit(
				&m_videoRenderer, std::memory_order_acquire);
		if (!renderer)
			continue;

		RendererLivenessSnapshot snapshot;
		if (!renderer->GetLivenessSnapshot(snapshot))
			continue;

		lastAlertTick = now;
		const auto ageMs = [now](uint64_t tick) -> unsigned long long
		{
			return static_cast<unsigned long long>(
				tick == 0 || tick > now ?
					(std::numeric_limits<ULONGLONG>::max)() : now - tick);
		};
		const ULONGLONG graphStarted =
			m_activeGraphRequestStartedTick.load(std::memory_order_acquire);
		DebugLog::Log(
			"UI liveness alert: message_age=%llums paint_age=%llums "
			"generation=%u queue=%zu/%zu+%zu/%zu buffering=%d "
			"input_age=%llums conversion_age=%llums dequeue_age=%llums "
			"deliver_start_age=%llums deliver_success_age=%llums "
			"delivery_lock_owner=%s reset_lock_owner=%s "
			"graph_request=%llu graph_generation=%u graph_age=%llums",
			static_cast<unsigned long long>(messageAge),
			ageMs(m_lastUiPaintTick.load(std::memory_order_acquire)),
			m_rendererGeneration.load(std::memory_order_acquire),
			snapshot.rawQueueDepth, snapshot.queueCapacity,
			snapshot.convertedQueueDepth, snapshot.queueCapacity,
			snapshot.buffering ? 1 : 0,
			ageMs(snapshot.lastInputTick),
			ageMs(snapshot.lastConversionTick),
			ageMs(snapshot.lastDequeueTick),
			ageMs(snapshot.lastDeliveryStartTick),
			ageMs(snapshot.lastDeliverySuccessTick),
			snapshot.deliveryInProgress ? "delivery-thread" : "none",
			snapshot.resetInProgress ? "reset-thread" : "none",
			static_cast<unsigned long long>(
				m_activeGraphRequestId.load(std::memory_order_acquire)),
			m_activeGraphRequestGeneration.load(std::memory_order_acquire),
			graphStarted == 0 ? 0 : ageMs(graphStarted));
	}
}



