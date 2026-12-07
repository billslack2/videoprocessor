#pragma once

// A change VP's renderer kept back under `profile_update_mode: never`; a deferred one
// counts as taken, and only the VP renderer's false counts, IRenderer's default being false.
//   - a source plugin's pick: refused, and every pick it made put back.
//   - its release: made all the same, and refused.
//   - a PATGEN switch's change: turning it on goes back; turning it off stays.

#include "vp_source_plugin.h"

namespace SourcePluginKeptBack
{
	// putBack: release every pick the plugin made.
	struct Answer
	{
		int32_t result;
		bool putBack;
	};
	inline Answer ForSelection(bool release, bool changed, bool keptBack)
	{
		if (!changed || !keptBack) return { VP_SOURCE_OK, false };
		return { VP_SOURCE_ERROR_STATE, !release };
	}

	inline bool PutBack(bool turnsOn, bool keptBack)
	{
		return turnsOn && keptBack;
	}
}
