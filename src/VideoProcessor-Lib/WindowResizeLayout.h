#pragma once
#include <windows.h>
#include <algorithm>

// Finish child layout before the renderer observes the new size. Window placement
// belongs to Windows and explicit UI actions; a resize must not restore old bounds.
namespace WindowResizeLayout
{
	// The separate fullscreen VP host has its own size notification. Dialog
	// WM_SIZE only lays out the operator UI while that host owns the picture.
	inline bool ShouldNotifyOnDialogSize(bool directShow,
		const void* rendererTarget, const void* fullscreenHost)
	{
		return directShow || !fullscreenHost || rendererTarget != fullscreenHost;
	}

	// The embedded target can be completely below a display even when the
	// operator controls still intersect it. Measure its client, in screen
	// coordinates, clipped to the parent. Never test the virtual desktop box:
	// it may include gaps between monitors.
	inline bool IsEmbeddedVpTarget(bool directShow, HWND target, HWND preview)
	{
		return !directShow && preview && target == preview;
	}

	inline bool PreviewRect(HWND window, HWND child, RECT& picture)
	{
		RECT parent{};
		if (!GetClientRect(child, &picture) || !GetClientRect(window, &parent))
			return false;
		MapWindowPoints(child, nullptr, reinterpret_cast<POINT*>(&picture), 2);
		MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&parent), 2);
		RECT clipped{};
		IntersectRect(&clipped, &picture, &parent);
		picture = clipped;
		return true;
	}

	inline bool IntersectsMonitor(const RECT& picture)
	{
		return !IsRectEmpty(&picture) &&
			MonitorFromRect(&picture, MONITOR_DEFAULTTONULL) != nullptr;
	}

	inline bool PreviewSuspended(HWND window, HWND child)
	{
		if (IsIconic(window) || !IsWindowVisible(child))
			return true;
		RECT picture{};
		return PreviewRect(window, child, picture) && !IntersectsMonitor(picture);
	}

	// Only restore a completely lost preview on an automatic placement
	// boundary. Keep deliberate moves, partial views and window sizes intact.
	inline bool RestorePreview(HWND window, HWND child)
	{
		RECT picture{}, outer{};
		if (IsIconic(window) || IsZoomed(window) || !PreviewRect(window, child, picture) ||
			IsRectEmpty(&picture) || IntersectsMonitor(picture) || !GetWindowRect(window, &outer))
			return false;
		MONITORINFO info{ sizeof(info) };
		if (!GetMonitorInfo(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info))
			return false;
		const auto& work = info.rcWork;
		const auto center = [](LONG low, LONG high, LONG extent) {
			return low + (std::max)(0L, (high - low - extent) / 2);
		};
		LONG x = center(work.left, work.right, outer.right - outer.left);
		LONG y = center(work.top, work.bottom, outer.bottom - outer.top);
		// An oversized dialog can fit its controls but still lose the video.
		if (x + picture.left - outer.left >= work.right)
			x = center(work.left, work.right, picture.right - picture.left) - (picture.left - outer.left);
		if (y + picture.top - outer.top >= work.bottom)
			y = center(work.top, work.bottom, picture.bottom - picture.top) - (picture.top - outer.top);
		return SetWindowPos(window, nullptr, x, y, 0, 0,
			SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER) != FALSE;
	}

	template<class LayoutChildren, class NotifyRenderer>
	void HandleSize(int width, int height,
		LayoutChildren&& layoutChildren, NotifyRenderer&& notifyRenderer)
	{
		layoutChildren(width, height);
		notifyRenderer();
	}
}
