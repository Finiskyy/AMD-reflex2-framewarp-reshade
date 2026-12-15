// Writes UniversalFrameWarp-crash.txt next to the add-on when the game crashes with the add-on involved: the
// exception, where it happened (module + offset) and the call chain, and the last steps the add-on took. The game
// still crashes as it would have (nothing is handled); the report is for finding the cause.
#pragma once
#include <windows.h>

namespace crash
{
	void start(HMODULE addon, const char *build);
	void stop();
	// The add-on's current step, kept for the report ("begin effects", ...). The text must stay valid (a literal).
	void step(const char *what);
	// Each step's first time is also written to the report file at once (the game may crash before ReShade flushes
	// its log).
	void first(const char *what);
}
