#pragma once

#include <cstddef>
#include <string>

namespace dev { class Hardware; }

// Half-open byte range [start, end) selected for a memory dump.
struct DumpRange
{
	bool requested = false;
	size_t start = 0;
	size_t end = 0; // excluded
};

// RAM-disk to dump (idx < 0 means no RAM-disk dump) and the half-open
// offset range [start, end) within the RAM-disk memory.
struct RamdiskDump
{
	int idx = -1;
	size_t start = 0;
	size_t end = 0; // excluded
};

int RunTestMode(dev::Hardware& hw, const std::string& romPath,
	int loadAddr, bool haltExit, int runFrames, int runCycles,
	bool dumpCpu, const DumpRange& dumpMemory, const RamdiskDump& dumpRamdisk,
	const std::string& screenshotPath, const std::string* keystrokes);
