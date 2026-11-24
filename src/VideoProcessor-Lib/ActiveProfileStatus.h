#pragma once
#include "ProfileSectionIdentity.h"
#include "ProfileGroups.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace ActiveProfileStatus
{
    constexpr uint32_t Version = 14;
    constexpr wchar_t MappingName[] = L"Local\\VideoProcessor.ActiveProfileStatus.v14";
    constexpr size_t MaximumActiveShaders = 16;
    constexpr size_t MaximumActiveProfiles = 128;

    struct Snapshot
    {
        uint32_t version = Version;
        uint32_t processId = 0;
        uint64_t generation = 0;
        char queue[96]{};
        char renderer[96]{};
        char color[96]{};
        char scaling[96]{};
        char output[96]{};
        char viewport[96]{};
        char zoom[96]{};
        char subtitles[96]{};
        char outputDisplay[96]{};
        char motion[96]{};
        uint32_t profileCount = 0;
        char profiles[MaximumActiveProfiles][130]{};
        uint64_t rendererGeneration = 0;
        uint64_t shaderGeneration = 0;
        uint32_t shaderAvailable = 0;
        uint32_t shaderCount = 0;
        char shaders[MaximumActiveShaders][96]{};
        char sourceEotf[32]{};
        char sourceColorSpace[32]{};
        char outputSummary[2048]{};
        uint32_t calibrationStatusAvailable = 0;
        uint32_t calibrationLutAttached = 0;
        uint64_t calibrationConfigIdentity = 0;
        char calibrationConfigPath[1024]{};
        // The input capturing now, which may differ from the saved one; empty with no device.
        char captureDevice[96]{};
        char captureInput[96]{};
    };

    inline void Copy(char* destination, size_t count, const std::string& value)
    {
        strncpy_s(destination, count, value.c_str(), _TRUNCATE);
    }

    inline std::string SectionFor(const char* root, const std::string& profile, const ConfigFile* configuration = nullptr)
    {
        if (configuration) return ProfileSectionIdentity::Resolve(*configuration, root, profile);
        if (profile.empty()) return {};
        return profile == "base" ? root : std::string(root) + "." + profile;
    }

    inline bool ShaderSetIsCurrent(const Snapshot& snapshot)
    {
        return snapshot.shaderAvailable != 0 &&
            snapshot.rendererGeneration != 0 &&
            snapshot.shaderGeneration == snapshot.rendererGeneration &&
            snapshot.shaderCount <= MaximumActiveShaders;
    }

    inline void Publish(uint32_t processId, uint64_t generation,
        const std::map<std::string, std::string>& selections,
        uint64_t rendererGeneration, bool shaderAvailable,
        const std::vector<std::string>& shaders,
        const std::string& sourceEotf = {},
        const std::string& sourceColorSpace = {},
        const std::string& outputSummary = {},
        bool calibrationStatusAvailable = false,
        bool calibrationLutAttached = false,
        uint64_t calibrationConfigIdentity = 0,
        const std::string& calibrationConfigPath = {}, const ConfigFile* configuration = nullptr,
        const std::string& captureDevice = {}, const std::string& captureInput = {})
    {
        static HANDLE mapping = nullptr;
        static Snapshot* shared = nullptr;
        if (!shared)
        {
            mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr,
                PAGE_READWRITE, 0, sizeof(Snapshot), MappingName);
            if (!mapping) return;
            shared = static_cast<Snapshot*>(MapViewOfFile(mapping,
                FILE_MAP_WRITE, 0, 0, sizeof(Snapshot)));
            if (!shared) { CloseHandle(mapping); mapping = nullptr; return; }
        }

        Snapshot next;
        next.processId = processId;
        next.generation = generation;
        const auto renderer = selections.find("display");
        const auto color = selections.find("color");
        const auto scaling = selections.find("scaling");
        const auto output = selections.find("output");
        const auto queue = selections.find("queue");
        const auto viewport = selections.find("viewport");
        const auto zoom = selections.find("zoom");
        const auto subtitles = selections.find("subtitles");
        const auto outputDisplay = selections.find("output_display");
        const auto motion = selections.find("motion");
        // Queue profiles use the first (root) profile whenever no conditional
        // selection overrides it. Publish that resolved default explicitly so
        // the editor can mark it active just like an explicitly selected one.
        Copy(next.queue, sizeof(next.queue), queue == selections.end() ?
            std::string("queue") : SectionFor("queue", queue->second, configuration));
        Copy(next.renderer, sizeof(next.renderer), renderer == selections.end() ?
            std::string() : SectionFor("vprenderer", renderer->second, configuration));
        Copy(next.color, sizeof(next.color), color == selections.end() ?
            std::string() : SectionFor("vprenderer.color", color->second, configuration));
        Copy(next.scaling, sizeof(next.scaling), scaling == selections.end() ?
            std::string() : SectionFor("vprenderer.scaling", scaling->second, configuration));
        Copy(next.output, sizeof(next.output), output == selections.end() ?
            std::string() : SectionFor("vprenderer.output", output->second, configuration));
        Copy(next.viewport, sizeof(next.viewport), viewport == selections.end() ?
            std::string() : SectionFor("vprenderer.viewport", viewport->second, configuration));
        Copy(next.zoom, sizeof(next.zoom), zoom == selections.end() ?
            std::string() : SectionFor("vprenderer.zoom", zoom->second, configuration));
        Copy(next.subtitles, sizeof(next.subtitles), subtitles == selections.end() ?
            std::string() : SectionFor("vprenderer.subtitles", subtitles->second, configuration));
        Copy(next.outputDisplay, sizeof(next.outputDisplay), outputDisplay == selections.end() ?
            std::string() : SectionFor("output_display", outputDisplay->second, configuration));
        Copy(next.motion, sizeof(next.motion), motion == selections.end() ?
            std::string() : SectionFor("vprenderer.motion", motion->second, configuration));
        // Publish all single-selection groups through one path. Named fields above
        // remain for older RPC consumers and specialized output diagnostics.
        for (const auto& selection : selections)
        {
            const auto* group = ProfileGroups::ForGroup(selection.first);
            if (!group || group->shader || selection.second.empty()) continue;
            const std::string section = SectionFor(group->section, selection.second, configuration);
            if (next.profileCount < MaximumActiveProfiles)
                Copy(next.profiles[next.profileCount++], sizeof(next.profiles[0]), section);
        }
        if (queue == selections.end() && next.profileCount < MaximumActiveProfiles)
            Copy(next.profiles[next.profileCount++], sizeof(next.profiles[0]), "queue");
        for (const auto& selection : selections)
        {
            if (next.profileCount == MaximumActiveProfiles)
                break;
            if (selection.first.rfind("state.", 0) == 0 && !selection.second.empty())
                Copy(next.profiles[next.profileCount++], sizeof(next.profiles[0]),
                    selection.first + "." + selection.second);
        }
        next.rendererGeneration = rendererGeneration;
        next.shaderAvailable = shaderAvailable ? 1u : 0u;
        next.shaderGeneration = shaderAvailable ? rendererGeneration : 0;
        next.shaderCount = shaderAvailable ? static_cast<uint32_t>(
            (std::min)(shaders.size(), MaximumActiveShaders)) : 0;
        for (uint32_t index = 0; index < next.shaderCount; ++index)
            Copy(next.shaders[index], sizeof(next.shaders[index]), shaders[index]);
        Copy(next.sourceEotf, sizeof(next.sourceEotf), sourceEotf);
        Copy(next.sourceColorSpace, sizeof(next.sourceColorSpace), sourceColorSpace);
        Copy(next.outputSummary, sizeof(next.outputSummary), outputSummary);
        next.calibrationStatusAvailable = calibrationStatusAvailable ? 1u : 0u;
        next.calibrationLutAttached = calibrationLutAttached ? 1u : 0u;
        next.calibrationConfigIdentity = calibrationConfigIdentity;
        Copy(next.calibrationConfigPath, sizeof(next.calibrationConfigPath), calibrationConfigPath);
        Copy(next.captureDevice, sizeof(next.captureDevice), captureDevice);
        Copy(next.captureInput, sizeof(next.captureInput), captureInput);
        *shared = next;
        MemoryBarrier();
    }

    inline bool Read(uint32_t expectedProcessId, Snapshot& result)
    {
        HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, MappingName);
        if (!mapping) return false;
        const auto* shared = static_cast<const Snapshot*>(MapViewOfFile(mapping,
            FILE_MAP_READ, 0, 0, sizeof(Snapshot)));
        if (!shared) { CloseHandle(mapping); return false; }
        MemoryBarrier();
        result = *shared;
        UnmapViewOfFile(shared);
        CloseHandle(mapping);
        // Config may be launched directly, without a VP-owned HWND. In that
        // case accept the only live publisher, but still require that its
        // process is alive. An editor launched by VP continues to require an
        // exact PID match.
        if (result.version != Version || result.processId == 0 ||
            (expectedProcessId != 0 && result.processId != expectedProcessId))
            return false;
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
            result.processId);
        if (!process) return false;
        DWORD exitCode = 0;
        const bool running = GetExitCodeProcess(process, &exitCode) &&
            exitCode == STILL_ACTIVE;
        CloseHandle(process);
        return running;
    }
}
