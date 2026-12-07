#pragma once

// The [pattern] keys: a live chart setting is sent at once and saved without
// Apply; any other key is read when the input starts, so Apply offers a restart.

#include <cctype>
#include <string>

namespace PatternLiveKeys
{
    inline bool SameName(const std::string& left, const char* right)
    {
        size_t index = 0;
        for (; index < left.size() && right[index]; ++index)
            if (std::tolower(static_cast<unsigned char>(left[index])) !=
                std::tolower(static_cast<unsigned char>(right[index])))
                return false;
        return index == left.size() && !right[index];
    }

    inline bool IsPatternSection(const std::string& section)
    {
        return SameName(section, "pattern");
    }

    inline bool IsLive(const std::string& key)
    {
        static const char* const live[] = {
            "chart_signal", "flash", "text",
            "hdr10", "hdr10_peak", "hdr10_min", "hdr10_maxcll", "hdr10_maxfall",
            "nits_from", "nits_to", "sdr_from", "sdr_to",
            "saturation", "ramp_peak", "dtm_hold", "dtm_size",
            "focus_width", "focus_colour",
            "sat_level", "sat_peak",
        };
        for (const char* name : live)
            if (SameName(key, name)) return true;
        return false;
    }

    inline bool NeedsRestart(const std::string& section, const std::string& key)
    {
        return IsPatternSection(section) && !IsLive(key);
    }
}
