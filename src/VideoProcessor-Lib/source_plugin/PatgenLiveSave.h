#pragma once

// A Patterns page setting is saved only if VP took it, or refused it only because
// the generator is not the active input, which reads it when it starts.

#include <string>

namespace PatgenLiveSave
{
	constexpr const char* NotActiveInput = "The pattern generator is not the active input.";

	inline bool Saved(bool taken, const std::string& answer)
	{
		return taken || answer == NotActiveInput;
	}
}
