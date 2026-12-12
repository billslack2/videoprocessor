#pragma once

#include <windows.h>
#include <string>

// A GDI source name can be reassigned to a different monitor during hotplug.
// Pin the monitor interface before changing its mode and resolve it in the
// active CCD snapshot used for every subsequent write and verification.
class DisplayModeTarget
{
public:
    using QueryDeviceInfo = decltype(&DisplayConfigGetDeviceInfo);

    bool Bind(const DISPLAYCONFIG_PATH_INFO* paths, size_t count, size_t index,
        QueryDeviceInfo query = DisplayConfigGetDeviceInfo)
    {
        if (index >= count || SharedSource(paths, count, index)) return false;
        const auto path = MonitorPath(paths[index], query);
        if (path.empty() || (!m_path.empty() && _wcsicmp(m_path.c_str(), path.c_str()) != 0))
            return false;
        m_path = path;
        return true;
    }

    bool Find(const DISPLAYCONFIG_PATH_INFO* paths, size_t count, size_t& index,
        std::wstring* gdiName, QueryDeviceInfo query = DisplayConfigGetDeviceInfo) const
    {
        if (m_path.empty()) return false;
        size_t match = count;
        for (size_t i = 0; i < count; ++i)
        {
            const auto path = MonitorPath(paths[i], query);
            if (_wcsicmp(m_path.c_str(), path.c_str()) != 0) continue;
            if (match != count || SharedSource(paths, count, i)) return false;
            match = i;
        }
        if (match == count) return false;
        if (gdiName)
        {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
            name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name),
                paths[match].sourceInfo.adapterId, paths[match].sourceInfo.id};
            if (query(&name.header) != ERROR_SUCCESS || !name.viewGdiDeviceName[0]) return false;
            *gdiName = name.viewGdiDeviceName;
        }
        index = match;
        return true;
    }

    const std::wstring& MonitorDevicePath() const { return m_path; }

private:
    static std::wstring MonitorPath(const DISPLAYCONFIG_PATH_INFO& path, QueryDeviceInfo query)
    {
        DISPLAYCONFIG_TARGET_DEVICE_NAME name{};
        name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(name),
            path.targetInfo.adapterId, path.targetInfo.id};
        return query(&name.header) == ERROR_SUCCESS ? name.monitorDevicePath : L"";
    }

    static bool SharedSource(const DISPLAYCONFIG_PATH_INFO* paths, size_t count, size_t index)
    {
        const auto& source = paths[index].sourceInfo;
        for (size_t i = 0; i < count; ++i)
        {
            const auto& other = paths[i].sourceInfo;
            if (i != index && source.id == other.id &&
                source.adapterId.LowPart == other.adapterId.LowPart &&
                source.adapterId.HighPart == other.adapterId.HighPart) return true;
        }
        return false;
    }

    std::wstring m_path;
};
