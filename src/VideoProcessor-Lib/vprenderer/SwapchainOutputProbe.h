#pragma once

#include <atlbase.h>
#include <dxgi.h>
#include <libplacebo/d3d11.h>

namespace SwapchainOutputProbe
{
    enum class FrameStatisticsScope { Unknown, SharedDesktop, SoleTarget, ExclusiveTarget };

    // A windowed swapchain's containing output identifies its destination,
    // but Windows can supply a different monitor's refresh counters.
    inline FrameStatisticsScope StatisticsScope(bool targetMatches, unsigned activePaths,
        bool targetCloned, bool exclusiveOnTarget)
    {
        if (!targetMatches || !activePaths) return FrameStatisticsScope::Unknown;
        if (activePaths == 1) return FrameStatisticsScope::SoleTarget;
        if (exclusiveOnTarget && !targetCloned) return FrameStatisticsScope::ExclusiveTarget;
        return FrameStatisticsScope::SharedDesktop;
    }

    inline bool HasTargetStatistics(FrameStatisticsScope scope)
    {
        return scope == FrameStatisticsScope::SoleTarget || scope == FrameStatisticsScope::ExclusiveTarget;
    }

    // Kernel flip events carry a source number, not the display-config
    // adapter LUID. Never guess between clones or equal IDs on two GPUs.
    inline UINT32 UniqueSourceId(const DISPLAYCONFIG_PATH_INFO* paths, UINT32 count, size_t match)
    {
        if (!paths || match >= count) return UINT32_MAX;
        const auto id = paths[match].sourceInfo.id;
        for (UINT32 n = 0; n < count; ++n)
            if (n != match && paths[n].sourceInfo.id == id) return UINT32_MAX;
        return id;
    }

    // A probe must not lend a COM reference to the subsequent same-HWND
    // recreation. DXGI permits only one live flip swapchain per window;
    // retaining the old chain makes libplacebo silently fall back to bitblt.
    inline bool Matches(pl_swapchain swapchain, IDXGISwapChain* owned,
        HMONITOR expected)
    {
        if (!expected) return false;
        CComPtr<IDXGISwapChain> native;
        if (owned) native = owned;
        else if (swapchain) native.Attach(pl_d3d11_swapchain_unwrap(swapchain));
        CComPtr<IDXGIOutput> output;
        DXGI_OUTPUT_DESC description{};
        return native && SUCCEEDED(native->GetContainingOutput(&output)) &&
            output && SUCCEEDED(output->GetDesc(&description)) &&
            description.Monitor == expected;
    }
}
