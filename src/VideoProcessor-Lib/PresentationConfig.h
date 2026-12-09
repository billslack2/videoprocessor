#pragma once
#include "ConfigFile.h"
#include "ConfigSchema.h"

// Device-wide DXGI pending-present cap, independent of the capture FIFO.
namespace PresentationConfig
{
    constexpr int DefaultDepth = 2;
    constexpr int MaximumDepth = 8;
    inline bool Validate(const ConfigFile& config, std::string& error)
    {
        const std::vector<ConfigSchema::KeyRule> rules = {
            ConfigSchema::Boolean("present_every_vsync"),
            ConfigSchema::Integer("presentation_queue_depth", 1, MaximumDepth),
            ConfigSchema::Integer("vp_render_mmcss", 0, 2),
            ConfigSchema::Boolean("vp_capture_mmcss"),
            ConfigSchema::Boolean("vp_conversion_above_normal"),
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
        config.TryGetBool("general","vp_capture_mmcss",s.capture);
        config.TryGetBool("general","vp_conversion_above_normal",s.conversion);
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
    // Active mixing already generates display-rate outputs. Never wrap it in
    // a second repeat clock; Auto configured but bypassed is still eligible.
    inline bool UseRepeatCadence(bool requested, bool mixing)
    {
        return requested && !mixing;
    }
    inline unsigned BufferCount(unsigned appliedDepth, bool blit)
    {
        return blit ? 1u : appliedDepth + 1u;
    }
}
