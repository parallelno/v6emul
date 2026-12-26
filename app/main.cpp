#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <iostream>
#include <string>
#include <format>
#include <vector>
#include <memory>
#include <cstdint>

#include "core/hardware.h"
#include "core/memory.h"
#include "core/debugger.h"
#include "core/fdd_consts.h"
#include "core/display.h"
#include "utils/utils.h"
#include "utils/args_parser.h"
#include "v6emul_version.h"

#include "server_mode.h"
#include "screenshot.h"
#include "test_mode.h"

namespace
{
	constexpr const char* APP_TITLE = "v6emul - Vector-06C Emulator";
	constexpr const char* APP_COPYRIGHT = "(c) Aleksandr Fedotovskikh <mailforfriend@gmail.com>";

	#define APP_HEADER \
		"Command-line emulator for the Vector-06C Soviet PC, version " \
		V6EMUL_VERSION "\n" \
		"(c) Aleksandr Fedotovskikh <mailforfriend@gmail.com>"

	// Preset names accepted by --boot-rom in addition to an explicit file path.
	constexpr const char* BOOT_ROM_DEFAULT1 = "default1";
	constexpr const char* BOOT_ROM_DEFAULT2 = "default2";
	constexpr const char* BOOT_ROM_DEFAULT1_PATH = "res/boot/boots.bin";
	constexpr const char* BOOT_ROM_DEFAULT2_PATH = "res/boot/boot.bin";

	auto ResolveBootRomPath(std::string bootRomPath) -> std::string
	{
		if (bootRomPath == BOOT_ROM_DEFAULT1) {
			return BOOT_ROM_DEFAULT1_PATH;
		}
		if (bootRomPath == BOOT_ROM_DEFAULT2) {
			return BOOT_ROM_DEFAULT2_PATH;
		}
		return bootRomPath;
	}

	auto CanLoadStartupFile(const std::string& path) -> bool
	{
		if (path.empty()) {
			return true;
		}

		if (dev::LoadFile(path)) {
			return true;
		}

		return static_cast<bool>(dev::LoadFile(dev::GetExecutableDir() + path));
	}

	// Parses a non-negative hex (0x...) or decimal address.
	auto ParseDumpAddr(const std::string& _str, size_t& _value) -> bool
	{
		if (_str.empty()) return false;

		errno = 0;
		char* endPtr = nullptr;
		const long long parsed = std::strtoll(_str.c_str(), &endPtr, 0);
		if (errno != 0 || endPtr != _str.c_str() + _str.size() || parsed < 0) return false;

		_value = static_cast<size_t>(parsed);
		return true;
	}

	// Parses the half-open dump range [start, end) from exactly two values.
	auto ParseDumpRange(const std::string& _flag, const std::vector<std::string>& _values,
		size_t _limit, size_t& _start, size_t& _end) -> bool
	{
		if (_values.size() != 2) {
			std::cerr << std::format(
				"Error: --{} expects either no range (full dump) or two addresses: --{} <start> <end> ([start, end), end excluded)",
				_flag, _flag) << std::endl;
			return false;
		}

		if (!ParseDumpAddr(_values[0], _start) || !ParseDumpAddr(_values[1], _end)) {
			std::cerr << std::format(
				"Error: invalid --{} range: '{}' '{}' (expected non-negative hex or decimal addresses)",
				_flag, _values[0], _values[1]) << std::endl;
			return false;
		}

		if (_start >= _end) {
			std::cerr << std::format(
				"Error: --{} range start (0x{:X}) must be less than end (0x{:X})",
				_flag, _start, _end) << std::endl;
			return false;
		}

		if (_end > _limit) {
			std::cerr << std::format(
				"Error: --{} range end (0x{:X}) exceeds the dumpable size (0x{:X})",
				_flag, _end, _limit) << std::endl;
			return false;
		}

		return true;
	}
}

// ── Entry point ──────────────────────────────────────────────────────
int main(int argc, char* argv[])
{
	dev::ArgsParser args(argc, argv, APP_HEADER);

	// Check for --version early
	if (args.HasFlag("version", "Print version and exit") || args.HasFlag("V")) {
		std::cout << V6EMUL_VERSION << "\n\n";
		return 0;
	}

	auto romPath = args.GetString("rom", "Path to a ROM file to load", false, "");
	auto bootRomPath = ResolveBootRomPath(args.GetString("boot-rom",
		"Boot ROM to map at address 0 on startup/reset: a file path, or preset default1 (res/boot/boots.bin) / default2 (res/boot/boot.bin)",
		false, ""));
	auto loadAddr = args.GetInt("load-addr", "ROM load address in hex (default: 0x100)", false, 0x100);
	auto fddPath = args.GetString("fdd", "Path to a floppy disk image to mount", false, "");
	auto fddDrive = args.GetInt("fdd-drive", "FDD drive index (0-3, default: 0)", false, 0);
	bool fddAutoboot = args.HasFlag("fdd-autoboot", "Reset and boot from the mounted floppy disk");
	auto runFrames = args.GetInt("run-frames", "Run for N frames then exit", false, 0);
	auto runCycles = args.GetInt("run-cycles", "Run for N CPU cycles then exit", false, 0);
	bool haltExit = args.HasFlag("halt-exit", "Stop execution when CPU executes HLT");
	bool dumpCpu = args.HasFlag("dump-cpu", "Print CPU registers on exit");
	bool dumpMemory = args.HasFlag("dump-memory");
	auto dumpMemoryValues = args.GetStringList("dump-memory",
		"Print RAM dump on exit; optional half-open range [start end) within the 64K RAM (hex or decimal)",
		false, "full 64K RAM");
	auto dumpRamdiskValues = args.GetStringList("dump-ramdisk",
		"Print RAM-disk N (0-7) contents on exit; optional half-open range [start end) within the 256K RAM-disk (hex or decimal)",
		false, "full RAM-disk");
	bool serve = args.HasFlag("serve", "Start the IPC server mode");
	auto tcpPort = args.GetInt("tcp-port", "TCP port for IPC server (default: 9876)", false, 9876);
	auto speed = args.GetString("speed", "Execution speed: 1%, 20%, 50%, 100%, 200%, max", false, "");
	auto colorFormat = args.GetString("color-format", "Pixel format for GET_FRAME_RAW: abgr (default), argb", false, "abgr");
	auto frameModeStr = args.GetString("frame-mode", "Frame region returned by IPC: full, bordered (default), borderless", false, "bordered");
	auto logLevel = args.GetString("log-level", "Log verbosity: error, warn, info, debug, trace", false, "info");
	auto screenshotPath = args.GetString("screenshot",
		"Store a screenshot in a file on exit; format is selected by the extension (.bmp or .jpg)",
		false, "");
	const auto keystrokes = args.GetStringList("keystrokes",
		"Play one quoted headless sequence, e.g. \"W:5,10,AR:.250,[AU,AR]1,Enter\"",
		false, "");
	const bool keystrokesRequested = args.HasFlag("keystrokes");
	if (keystrokesRequested && keystrokes.empty()) {
		args.RequirementMsg("keystrokes");
	}
	const bool screenshotRequested = args.HasFlag("screenshot");
	if (screenshotRequested && screenshotPath.empty()) {
		args.RequirementMsg("screenshot");
	}

	if (!args.IsRequirementSatisfied()) return 1;
	if (!args.CheckUnknownArgs()) return 1;
	if (args.HasFlag("help") || args.HasFlag("h")) return 0;
	if (serve) std::setvbuf(stdout, nullptr, _IONBF, 0);

	if (keystrokesRequested && (serve || keystrokes.size() != 1)) {
		std::cerr << "Error: --keystrokes expects one quoted sequence and cannot be used with --serve\n";
		return 1;
	}

	bool testMode = haltExit || runFrames > 0 || runCycles > 0 || keystrokesRequested;

	if (screenshotRequested) {
		if (!testMode) {
			std::cerr << "Error: --screenshot requires --halt-exit, --run-frames, or --run-cycles (or --keystrokes)"
				<< std::endl;
			return 1;
		}
		dev::ScreenshotFormat screenshotFormat;
		if (!dev::DetectScreenshotFormat(screenshotPath, screenshotFormat)) {
			std::cerr << std::format(
				"Error: unsupported screenshot extension for '{}' (supported: .bmp, .jpg)",
				screenshotPath) << std::endl;
			return 1;
		}
	}

	// Banner mode: no flags at all
	if (!testMode && !serve) {
		std::cout << std::format(
			"{}\nUse --serve to start the IPC server, or\n"
			"    --halt-exit, --run-frames, --run-cycles, or --keystrokes for test mode.",
			APP_TITLE) << std::endl << std::endl;
		return 0;
	}

	auto resolvedBootPath = dev::ResolvePath(bootRomPath);
	if (!bootRomPath.empty() && !dev::IsFileExist(resolvedBootPath)) {
		std::cerr << std::format("Error: boot ROM file does not exist: {}, {}", bootRomPath, resolvedBootPath) << std::endl;
		return 1;
	}

	if (fddDrive < 0 || fddDrive > 3) {
		std::cerr << std::format("Error: --fdd-drive must be 0-3, got {}", fddDrive) << std::endl;
		return 1;
	}

	// --dump-memory [<start> <end>]
	DumpRange dumpMemoryRange;
	if (dumpMemory) {
		dumpMemoryRange = {true, 0, dev::Memory::MEMORY_MAIN_LEN};
		if (!dumpMemoryValues.empty() && !ParseDumpRange("dump-memory", dumpMemoryValues,
			dev::Memory::MEMORY_MAIN_LEN, dumpMemoryRange.start, dumpMemoryRange.end)) {
			return 1;
		}
	}

	// --dump-ramdisk <N> [<start> <end>]
	RamdiskDump dumpRamdiskRange;
	if (!dumpRamdiskValues.empty()) {
		if (dumpRamdiskValues.size() != 1 && dumpRamdiskValues.size() != 3) {
			std::cerr << "Error: --dump-ramdisk expects: --dump-ramdisk <N> [<start> <end>] "
				"([start, end) within the RAM-disk, end excluded)" << std::endl;
			return 1;
		}

		size_t diskIdx = 0;
		if (!ParseDumpAddr(dumpRamdiskValues[0], diskIdx) || diskIdx >= dev::Memory::RAM_DISK_MAX) {
			std::cerr << std::format("Error: --dump-ramdisk index must be 0-{}, got '{}'",
				dev::Memory::RAM_DISK_MAX - 1, dumpRamdiskValues[0]) << std::endl;
			return 1;
		}

		size_t rangeStart = 0;
		size_t rangeEnd = dev::Memory::MEMORY_RAMDISK_LEN;
		if (dumpRamdiskValues.size() == 3) {
			std::vector<std::string> rangeValues(dumpRamdiskValues.begin() + 1, dumpRamdiskValues.end());
			if (!ParseDumpRange("dump-ramdisk", rangeValues, dev::Memory::MEMORY_RAMDISK_LEN,
				rangeStart, rangeEnd)) {
				return 1;
			}
		}

		dumpRamdiskRange = {static_cast<int>(diskIdx), rangeStart, rangeEnd};
	}

	dev::Display::ColorFormat colorFormatEnum = dev::Display::ColorFormat::ABGR;
	if (colorFormat == "argb") {
		colorFormatEnum = dev::Display::ColorFormat::ARGB;
	} else if (colorFormat != "abgr") {
		std::cerr << std::format("Error: --color-format must be 'abgr' or 'argb', got '{}'", colorFormat) << std::endl;
		return 1;
	}

	dev::Display::FrameMode frameMode = dev::Display::FrameMode::BORDERED;
	if (frameModeStr == "full") {
		frameMode = dev::Display::FrameMode::FULL;
	} else if (frameModeStr == "bordered") {
		frameMode = dev::Display::FrameMode::BORDERED;
	} else if (frameModeStr == "borderless") {
		frameMode = dev::Display::FrameMode::BORDERLESS;
	} else {
		std::cerr << std::format("Error: --frame-mode must be 'full', 'bordered', or 'borderless', got '{}'", frameModeStr) << std::endl;
		return 1;
	}

	// Create hardware (heap-allocated due to ~2MB Memory inside)
	auto hw = std::make_unique<dev::Hardware>(bootRomPath, "", true);
	auto debugger = testMode ? nullptr : std::make_unique<dev::Debugger>(*hw);

	// Apply frame mode
	hw->Request(dev::Hardware::Req::SET_FRAME_MODE,
		{{"frameMode", static_cast<int>(frameMode)}});

	// Apply speed setting if provided
	if (!speed.empty()) {
		int speedIdx = -1;
		if (speed == "1%")   speedIdx = static_cast<int>(dev::Hardware::ExecSpeed::_1PERCENT);
		else if (speed == "20%")  speedIdx = static_cast<int>(dev::Hardware::ExecSpeed::_20PERCENT);
		else if (speed == "50%")  speedIdx = static_cast<int>(dev::Hardware::ExecSpeed::HALF);
		else if (speed == "100%") speedIdx = static_cast<int>(dev::Hardware::ExecSpeed::NORMAL);
		else if (speed == "200%") speedIdx = static_cast<int>(dev::Hardware::ExecSpeed::X2);
		else if (speed == "max")  speedIdx = static_cast<int>(dev::Hardware::ExecSpeed::MAX);
		if (speedIdx >= 0) {
			hw->Request(dev::Hardware::Req::SET_CPU_SPEED, {{"speed", speedIdx}});
		}
	}

	// Mount FDD if provided
	if (!fddPath.empty()) {
		auto fddData = dev::LoadFile(fddPath);
		if (!fddData) {
			std::cerr << std::format("Error: failed to load FDD image: {}", fddPath) << std::endl;
			return 1;
		}
		std::cout << std::format("Mounting FDD: {} ({} bytes) on drive {}", fddPath, fddData->size(), fddDrive) << std::endl;
		fddData->resize(FDD_SIZE, 0);
		nlohmann::json mountJ = {
			{"driveIdx", fddDrive},
			{"data", *fddData},
			{"path", fddPath}
		};
		hw->Request(dev::Hardware::Req::LOAD_FDD, mountJ);
		if (fddAutoboot) {
			hw->Request(dev::Hardware::Req::RESET);
		}
	}

	if (testMode) {
		return RunTestMode(*hw, romPath, loadAddr, haltExit, runFrames, runCycles, dumpCpu,
			dumpMemoryRange, dumpRamdiskRange, screenshotPath,
			keystrokesRequested ? &keystrokes.front() : nullptr);
	}

	// Server mode: load ROM if provided
	if (!romPath.empty()) {
		auto res = dev::LoadFile(romPath);
		if (!res) {
			std::cerr << std::format("Error: failed to load ROM file: {}", romPath) << std::endl;
			return 1;
		}
		std::cout << std::format("Loading ROM: {} ({} bytes) at 0x{:04X}", romPath, res->size(), loadAddr) << std::endl;
		nlohmann::json setMemJ = {
			{"addr", loadAddr},
			{"data", *res}
		};
		hw->Request(dev::Hardware::Req::SET_MEM, setMemJ);
		hw->Request(dev::Hardware::Req::RESTART);
	}

	// Server mode
	return RunServerMode(*hw, static_cast<uint16_t>(tcpPort), colorFormatEnum);
}
