/*
 * Copyright(C) 2026 Bill Slack
 * SPDX-License-Identifier: GPL-3.0-only
 */
#pragma once

#include <microsoft_directshow/MadVRRuntimeInterfaces.h>
#include <NlsGeometryPolicy.h>
#include <cstdint>

// videoCropRect is in input raster coordinates. Output rectangles and
// arAdjustedVideoSize reflect our own output DAR and cannot measure the source.
inline NlsSourceGeometry ReadMadVRNlsSourceGeometry(IMadVRInfo* info,
	int rasterWidth, int rasterHeight, bool allowNearFull = false)
{
	if (!info || rasterWidth <= 0 || rasterHeight <= 0)
		return {};
	SIZE before{}, after{};
	RECT crop{}, check{};
	if (info->GetSize("originalVideoSize", &before) != S_OK ||
		info->GetRect("videoCropRect", &crop) != S_OK ||
		info->GetSize("originalVideoSize", &after) != S_OK ||
		info->GetRect("videoCropRect", &check) != S_OK ||
		after.cx != before.cx || after.cy != before.cy ||
		crop.left != check.left || crop.top != check.top ||
		crop.right != check.right || crop.bottom != check.bottom)
		return {};
	const auto source = ResolveNlsSourceGeometry(true, crop.left, crop.top,
		crop.right, crop.bottom, rasterWidth, rasterHeight);
	if (!source.valid)
		return {};
	if (before.cx == rasterWidth && before.cy == rasterHeight)
		return source;

	// madVR can report the cropped extent as originalVideoSize while keeping
	// videoCropRect offset in the input raster. A smaller origin-aligned pair
	// is ambiguous with a different input format during graph transitions.
	const bool nearFull = allowNearFull && rasterWidth - crop.right <= 1 &&
		rasterHeight - crop.bottom <= 1 && crop.left == 0 && crop.top == 0;
	if ((crop.left > 0 || crop.top > 0 || nearFull) &&
		before.cx == crop.right - crop.left && before.cy == crop.bottom - crop.top)
		return source;
	return {};
}

// Graph-owner state only. madVR owns detection and its temporal stabilization.
// Keep the last successful source rectangle across unavailable feedback, within
// this graph and input raster only. Never infer a rectangle before acquisition.
class MadVRNlsSourceGeometryState
{
public:
	uint64_t Update(const NlsSourceGeometry& geometry,
		int rasterWidth, int rasterHeight)
	{
		if (rasterWidth != m_rasterWidth || rasterHeight != m_rasterHeight)
		{
			Reset();
			m_rasterWidth = rasterWidth;
			m_rasterHeight = rasterHeight;
		}
		m_usingLastKnown = !geometry.valid && m_geometry.valid;
		if (!geometry.valid || rasterWidth <= 0 || rasterHeight <= 0)
			return m_generation;
		if (geometry.valid != m_geometry.valid ||
			(geometry.valid && (geometry.left != m_geometry.left ||
				geometry.top != m_geometry.top ||
				geometry.right != m_geometry.right ||
				geometry.bottom != m_geometry.bottom ||
				geometry.aspect != m_geometry.aspect)))
			++m_generation;
		m_geometry = geometry;
		return m_generation;
	}
	const NlsSourceGeometry& Geometry() const { return m_geometry; }
	bool UsingLastKnown() const { return m_usingLastKnown; }
	void Reset()
	{
		m_geometry = {};
		m_rasterWidth = m_rasterHeight = 0;
		m_usingLastKnown = false;
		++m_generation;
	}
private:
	NlsSourceGeometry m_geometry;
	int m_rasterWidth = 0, m_rasterHeight = 0;
	bool m_usingLastKnown = false;
	uint64_t m_generation = 0;
};
