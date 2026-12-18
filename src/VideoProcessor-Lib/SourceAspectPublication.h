#pragma once

#include "ActivePictureTransitionModel.h"
#include "AspectRatioOsd.h"

// Renderer-thread observer of committed physical publications. Keep repeated
// measurements and same-size translations off the UI message queue.
struct SourceAspectPublication
{
	DetectedPictureAspect last;

	void BeginSource(uint64_t generation)
	{
		if (generation > last.sourceGeneration)
			last = { generation };
	}

	bool Publish(uint64_t generation, uint64_t publication,
		const ActivePictureBounds& bounds, ActivePictureClassification classification,
		ActivePictureAuthorityOrigin origin)
	{
		if (!generation || generation != last.sourceGeneration ||
			publication <= last.publicationGeneration ||
			origin != ActivePictureAuthorityOrigin::NATIVE ||
			(classification != ActivePictureClassification::BAR_CROP_TRUSTED &&
			 classification != ActivePictureClassification::FULL_RASTER_TRUSTED) ||
			bounds.right <= bounds.left || bounds.bottom <= bounds.top)
			return false;
		const double ratio = double(bounds.right - bounds.left) / (bounds.bottom - bounds.top);
		const bool changed = ratio != last.ratio;
		last = { generation, publication, ratio, true };
		return changed;
	}
};
