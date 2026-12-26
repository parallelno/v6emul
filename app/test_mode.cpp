#include "test_mode.h"
#include "screenshot.h"

#include <iostream>
#include <format>
#include <vector>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <unordered_map>

#include "core/hardware.h"
#include "core/memory.h"
#include "utils/utils.h"

namespace
{
	int GetKeyCode(std::string_view name)
	{
		using enum dev::KeyCode;
		static const std::unordered_map<std::string_view, dev::KeyCode> names = {
			{"SPACE", SPACE}, {"ENTER", RETURN}, {"RETURN", RETURN}, {"TAB", TAB},
			{"BACKSPACE", BACKSPACE}, {"ESC", ESCAPE}, {"ESCAPE", ESCAPE},
			{"SHIFT", LSHIFT}, {"LSHIFT", LSHIFT}, {"RSHIFT", RSHIFT},
			{"CTRL", LCTRL}, {"LCTRL", LCTRL}, {"ALT", LALT}, {"LALT", LALT},
			{"RALT", RALT}, {"LGUI", LGUI},
			{"AU", UP}, {"UP", UP}, {"AD", DOWN}, {"DOWN", DOWN},
			{"AL", LEFT}, {"LEFT", LEFT}, {"AR", RIGHT}, {"RIGHT", RIGHT},
			{"F1", F1}, {"F2", F2}, {"F3", F3}, {"F4", F4},
			{"F5", F5}, {"F6", F6}, {"F7", F7}, {"F8", F8},
			{"MINUS", MINUS}, {"PLUS", PLUS}, {"LBRACKET", LBRACKET}, {"RBRACKET", RBRACKET},
			{"BACKSLASH", BACKSLASH}, {"SEMICOLON", SEMICOLON}, {"APOSTROPHE", APOSTROPHE},
			{"GRAVE", GRAVE}, {"COMMA", COMMA}, {"PERIOD", PERIOD}, {"SLASH", SLASH},
		};
		if (name.size() == 5 && name.starts_with("NUM_") && name[4] >= '0' && name[4] <= '9') {
			return name[4];
		}
		if (name.size() == 1 && ((name[0] >= 'A' && name[0] <= 'Z') ||
			(name[0] >= '0' && name[0] <= '9'))) return name[0];
		if (auto it = names.find(name); it != names.end()) return static_cast<int>(it->second);
		return 0;
	}

	bool ParseKeystrokes(std::string sequence, nlohmann::json& steps)
	{
		std::erase_if(sequence, [](char c) { return std::string_view(" \t\r\n").find(c) != std::string_view::npos; });
		for (auto& c : sequence) {
			if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
		}

		constexpr uint64_t tapCycles = dev::CpuI8080::CLOCK / dev::Display::FRAMES_PER_SECOND;
		std::string_view rest = sequence;
		for (size_t step = 1; ; ++step) {
			const auto fail = [step](const auto& error) {
				std::cerr << std::format("Error: --keystrokes step {}: {}\n", step, error);
				return false;
			};
			if (rest.empty() || rest.front() == ',') return fail("empty step");

			std::string_view keys;
			std::string_view duration;
			bool hasDuration = false;
			size_t end;
			const bool chord = rest.front() == '[';
			if (chord) {
				const auto close = rest.find(']');
				if (close == std::string_view::npos) return fail("missing ']' in key group");
				keys = rest.substr(1, close - 1);
				end = rest.find(',', close + 1);
				duration = rest.substr(close + 1, end == std::string_view::npos ? end : end - close - 1);
				hasDuration = !duration.empty();
				if (duration.starts_with(':')) duration.remove_prefix(1);
			} else {
				end = rest.find(',');
				const auto item = rest.substr(0, end);
				const auto colon = item.find(':');
				if (colon != std::string_view::npos) {
					keys = item.substr(0, colon);
					if (keys.empty()) return fail("missing key before ':'");
					duration = item.substr(colon + 1);
					hasDuration = true;
				} else if (std::string_view("0123456789.+-").find(item.front()) != std::string_view::npos) {
					duration = item;
					hasDuration = true;
				} else {
					keys = item;
				}
			}

			std::vector<int> codes;
			if (chord || !keys.empty()) {
				for (;;) {
					const auto comma = keys.find(',');
					const auto name = keys.substr(0, comma);
					if (name.empty()) return fail("empty key in key group");
					const auto code = GetKeyCode(name);
					if (!code) return fail(std::format("unknown key '{}'", name));
					if (std::find(codes.begin(), codes.end(), code) == codes.end()) codes.push_back(code);
					if (comma == std::string_view::npos) break;
					keys.remove_prefix(comma + 1);
				}
			}

			uint64_t cycles = tapCycles;
			if (hasDuration) {
				double seconds = 0;
				const auto* last = duration.data() + duration.size();
				const auto [ptr, ec] = std::from_chars(duration.data(), last, seconds, std::chars_format::fixed);
				const auto requested = seconds * dev::CpuI8080::CLOCK;
				if (ec != std::errc{} || ptr != last || !(requested > 0 && requested < 0x1p63)) {
					return fail(std::format("invalid duration '{}' (expected positive decimal seconds)", duration));
				}
				cycles = static_cast<uint64_t>(std::ceil(requested));
			}
			steps.push_back({{"keys", codes}, {"cycles", cycles}});
			if (!hasDuration) steps.push_back({{"keys", nlohmann::json::array()}, {"cycles", tapCycles}});
			if (end == std::string_view::npos) return true;
			rest.remove_prefix(end + 1);
		}
	}

	// Prints bytes of [_start, _end) as 16-byte rows aligned by the row address.
	// Bytes outside the range are printed as spaces to keep columns aligned.
	void DumpHexRange(const uint8_t* _data, size_t _dataLen,
		size_t _start, size_t _end, int _addrWidth)
	{
		if (_start >= _dataLen) return;

		_end = std::min(_end, _dataLen);
		for (size_t rowAddr = _start & ~static_cast<size_t>(0xF); rowAddr < _end; rowAddr += 16) {
			std::cout << std::format("{:0{}X}:", rowAddr, _addrWidth);
			for (size_t addr = rowAddr; addr < rowAddr + 16; addr++) {
				if (addr < _start || addr >= _end) {
					std::cout << "   ";
				} else {
					std::cout << std::format(" {:02X}", _data[addr]);
				}
			}
			std::cout << std::endl;
		}
	}
}

int RunTestMode(dev::Hardware& _hw, const std::string& _romPath,
	int _loadAddr, bool _haltExit, int _runFrames, int _runCycles,
	bool _dumpCpu, const DumpRange& _dumpMemory, const RamdiskDump& _dumpRamdisk,
	const std::string& _screenshotPath, const std::string* _keystrokes)
{
	auto keySteps = nlohmann::json::array();
	if (_keystrokes && !ParseKeystrokes(*_keystrokes, keySteps)) return 1;

	// Load ROM file
	std::vector<uint8_t> romData;
	if (!_romPath.empty()) {
		auto res = dev::LoadFile(_romPath);
		if (!res) {
			std::cerr << std::format("Error: failed to load ROM file: {}", _romPath) << std::endl;
			return 1;
		}
		romData = std::move(*res);
	}

	// Set up test port output callback
	_hw.SetDebugPortOutCallback([](uint8_t port, uint8_t value) {
		std::cout << std::format("TEST_OUT port=0x{:02X} value=0x{:02X}", port, value) << std::endl;
	});

	// Load ROM data into RAM
	if (!romData.empty()) {
		nlohmann::json setMemJ = {
			{"addr", _loadAddr},
			{"data", romData}
		};
		_hw.Request(dev::Hardware::Req::SET_MEM, setMemJ);

		// Restart into RAM execution after loading a test ROM image.
		_hw.Request(dev::Hardware::Req::RESTART);
	}

	// Run headless with stop conditions
	nlohmann::json headlessJ = {
		{"haltExit", _haltExit},
		{"maxFrames", static_cast<uint64_t>(std::max(0, _runFrames))},
		{"maxCycles", static_cast<uint64_t>(std::max(0, _runCycles))},
		{"keySteps", std::move(keySteps)}
	};
	auto result = _hw.Request(dev::Hardware::Req::RUN_HEADLESS, headlessJ);

	if (!result) {
		std::cerr << "Error: headless run failed" << std::endl;
		return 1;
	}

	auto resJ = *result;
	auto pc = resJ["pc"].get<uint16_t>();
	auto cc = resJ["cc"].get<uint64_t>();
	auto frames = resJ["frames"].get<uint64_t>();
	auto halted = resJ["halted"].get<bool>();

	if (halted) {
		std::cout << std::format("HALT at PC=0x{:04X} after {} cpu_cycles {} frames", pc, cc, frames) << std::endl;
	} else {
		std::cout << std::format("EXIT at PC=0x{:04X} after {} cpu_cycles {} frames", pc, cc, frames) << std::endl;
	}

	if (_dumpCpu) {
		auto af = resJ["af"].get<uint16_t>();
		auto bc = resJ["bc"].get<uint16_t>();
		auto de = resJ["de"].get<uint16_t>();
		auto hl = resJ["hl"].get<uint16_t>();
		auto sp = resJ["sp"].get<uint16_t>();

		std::cout << std::format("CPU: A={:02X} F={:02X} B={:02X} C={:02X} D={:02X} E={:02X} H={:02X} L={:02X}",
			af >> 8, af & 0xFF, bc >> 8, bc & 0xFF, de >> 8, de & 0xFF, hl >> 8, hl & 0xFF) << std::endl;
		std::cout << std::format("     PC={:04X} SP={:04X} CC={}", pc, sp, cc) << std::endl;
	}

	if (_dumpMemory.requested) {
		auto ram = _hw.GetRam();
		if (ram) {
			std::cout << "MEMORY:" << std::endl;
			DumpHexRange(ram->data(), dev::Memory::MEMORY_MAIN_LEN,
				_dumpMemory.start, _dumpMemory.end, 4);
		}
	}

	if (_dumpRamdisk.idx >= 0 && _dumpRamdisk.idx < static_cast<int>(dev::Memory::RAM_DISK_MAX)) {
		auto ram = _hw.GetRam();
		if (ram) {
			size_t base = dev::Memory::MEMORY_MAIN_LEN
				+ static_cast<size_t>(_dumpRamdisk.idx) * dev::Memory::MEMORY_RAMDISK_LEN;
			std::cout << std::format("RAMDISK {}:", _dumpRamdisk.idx) << std::endl;
			DumpHexRange(ram->data() + base, dev::Memory::MEMORY_RAMDISK_LEN,
				_dumpRamdisk.start, _dumpRamdisk.end, 6);
		}
	}

	if (!_screenshotPath.empty()) {
		auto frame = _hw.GetDisplayState().frameBufferP;
		if (!frame) {
			std::cerr << "Error: no frame available for screenshot" << std::endl;
			return 1;
		}

		std::string error;
		if (!dev::SaveScreenshot(_screenshotPath, *frame,
			_hw.GetIoState().displayMode, error)) {
			std::cerr << "Error: " << error << std::endl;
			return 1;
		}
	}

	return 0;
}
