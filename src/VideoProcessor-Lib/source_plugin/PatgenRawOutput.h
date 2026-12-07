#pragma once

// "Raw output: no VP processing" is never saved and off at every start, so the page
// asks raw_state: VP answers OK for 1, refuses with Off for 0, else leaves the box.

#include <cstdint>
#include <string>

namespace PatgenRawOutput
{
	constexpr const char* StateCommand = "raw_state";
	constexpr const char* Off = "Raw output is off.";

	inline bool IsOn(int32_t answer)
	{
		return answer == 1;
	}

	inline bool IsOff(int32_t answer)
	{
		return answer == 0;
	}

	// The page's other live switches, read the same way.
	constexpr const char* OneToOneStateCommand = "one_to_one_state";
	constexpr const char* OneToOneOff = "ColourSpace patches 1:1 is off.";

	// nullptr for anything but a state command.
	inline const char* OffTextFor(const std::string& command)
	{
		if (command == StateCommand) return Off;
		if (command == OneToOneStateCommand) return OneToOneOff;
		return nullptr;
	}
}
