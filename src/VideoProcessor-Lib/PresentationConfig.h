#pragma once
#include "ConfigFile.h"
#include "ConfigSchema.h"
#include <cmath>

// Device-wide DXGI pending-present cap, independent of the capture FIFO.
namespace PresentationConfig
{
    constexpr int DefaultDepth = 2;
    constexpr int MaximumDepth = 8;
    // NormalizeName also strips command-line prefixes. A file value like
    // -1 must never silently opt a driver callback into priority changes.
    inline ConfigSchema::KeyRule SchedulingSwitch(const char* key)
    {
        auto rule = ConfigSchema::Boolean(key);
        rule.validator = [valid=rule.validator](const std::string& text) {
            const auto value = ConfigFile::Trim(text);
            return !value.empty() && value[0] != '-' && value[0] != '/' && valid(value);
        };
        return rule;
    }
    inline bool Validate(const ConfigFile& config, std::string& error)
    {
        const std::vector<ConfigSchema::KeyRule> rules = {
            ConfigSchema::Boolean("present_every_vsync"),
            ConfigSchema::Boolean("optimize_startup_delay"),
            ConfigSchema::Integer("presentation_queue_depth", 1, MaximumDepth),
            ConfigSchema::Integer("vp_render_mmcss", 0, 2),
            PresentationConfig::SchedulingSwitch("vp_capture_mmcss"),
            PresentationConfig::SchedulingSwitch("vp_conversion_above_normal"),
            ConfigSchema::Integer("vp_gpu_priority", 0, 2)
        };
        // Validate only owned fields here; other owners validate their fields.
        for (const auto& rule : rules) {
            std::string value;
            if (config.TryGetString("general", rule.key, value) && !rule.validator(value)) {
                error = std::string("[general] key '") + rule.key + "' has an invalid presentation value";
                return false;
            }
        }
        return true;
    }
    // File-only trial settings. Absent keys preserve the existing scheduling.
    struct Scheduling {
        int playback = 0, gpu = 0;
        bool capture = false, conversion = false;
    };
    inline Scheduling ReadScheduling(const ConfigFile& config)
    {
        Scheduling s;
        const auto level = [&](const char* key) {
            std::string text;
            return config.TryGetString("general", key, text) &&
                ConfigSchema::Integer(key, 0, 2).validator(text) ? std::stoi(text) : 0;
        };
        s.playback = level("vp_render_mmcss");
        s.gpu = level("vp_gpu_priority");
        const auto enabled = [&](const char* key) {
            std::string text;
            bool value = false;
            return config.TryGetString("general",key,text) && SchedulingSwitch(key).validator(text) &&
                config.TryGetBool("general",key,value) && value;
        };
        s.capture = enabled("vp_capture_mmcss");
        s.conversion = enabled("vp_conversion_above_normal");
        return s;
    }
    inline int Depth(const ConfigFile& config)
    {
        std::string value;
        if (!config.TryGetString("general", "presentation_queue_depth", value) ||
            !ConfigSchema::Integer("presentation_queue_depth", 1, MaximumDepth).validator(value))
            return DefaultDepth;
        return std::stoi(value);
    }
    // Allow normal oscillator/measurement error while distinguishing 60 from
    // 60000/1001. This selects a presentation mode; it never adjusts a rate.
    inline bool MatchedSourceRate(double sourceHz, double displayHz)
    {
        constexpr double maxRelativeError = 200.0e-6;
        return std::isfinite(sourceHz) && sourceHz > 0.0 && std::isfinite(displayHz) &&
            std::abs(displayHz - sourceHz) <= sourceHz * maxRelativeError;
    }
    inline bool MatchedCaptureRate(double captureHz, double displayHz)
    {
        return captureHz >= 10.0 && captureHz <= 240.0 &&
            displayHz >= 10.0 && displayHz <= 500.0 &&
            MatchedSourceRate(captureHz, displayHz);
    }
    inline bool UseRepeatCadence(bool requested, bool temporalActive, double sourceHz, double displayHz)
    {
        return requested && !temporalActive && MatchedSourceRate(sourceHz, displayHz);
    }
    inline unsigned BufferCount(unsigned appliedDepth, bool blit)
    {
        return blit ? 1u : appliedDepth + 1u;
    }
}
