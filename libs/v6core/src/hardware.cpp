#include "core/hardware.h"
#include "utils/str_utils.h"

#include <atomic>

namespace
{
	constexpr uint64_t MAX_SAFE_INTEGER = 9007199254740991ULL;
	std::atomic<uint64_t> nextSessionId = 0;

	auto SafeCounter(const uint64_t value) -> uint64_t
	{
		if (value > MAX_SAFE_INTEGER) throw std::overflow_error("hardware statistics require a bigint schema");
		return value;
	}
}

dev::Hardware::Hardware(const std::string& _pathBootData,
		const std::string& _pathRamDiskData, const bool _ramDiskClearAfterRestart)
	:
	m_status(Status::STOP),
	m_memory(_pathBootData, _pathRamDiskData, _ramDiskClearAfterRestart),
	m_keyboard(),
	m_timer(),
	m_ay(),
	m_aywrapper(m_ay),
	m_audio(m_timer, m_aywrapper),
	m_fdc(),
	m_io(m_keyboard, m_memory, m_timer, m_ay, m_fdc),
	m_cpu(
		m_memory,
		std::bind(&IO::PortIn, &m_io, std::placeholders::_1),
		std::bind(&IO::PortOut, &m_io, std::placeholders::_1, std::placeholders::_2)),
	m_display(m_memory, m_io)
{
	Init();
	m_hostKeyboard = m_keyboard.GetState();
	m_sessionId = ++nextSessionId;
	m_sessionStartCycles = GetTotalCycles();
	m_sessionStartFrames = GetTotalFrames();
	m_runStartCycles = m_sessionStartCycles;
	m_sessionStartTime = std::chrono::steady_clock::now();
	m_stopRecord = {
		{"sequence", 0},
		{"reason", "unknown"},
		{"pc", m_cpu.GetPC()},
		{"globalInstructionAddress", m_memory.GetGlobalAddr(m_cpu.GetPC(), Memory::AddrSpace::RAM)}
	};
	m_executionThread = std::thread(&Hardware::Execution, this);
}

void dev::Hardware::BeginSession()
{
	Request(Req::INTERNAL_BEGIN_SESSION);
}

auto dev::Hardware::GetTotalCycles() const -> uint64_t
{
	return m_cycleOffset + m_cpu.GetCC();
}

auto dev::Hardware::GetTotalFrames() const -> uint64_t
{
	return m_frameOffset + m_display.GetFrameNum();
}

dev::Hardware::~Hardware()
{
	if (m_status != Status::EXIT) {
		Request(Hardware::Req::EXIT);
	}
	if (m_executionThread.joinable()) {
		m_executionThread.join();
	}
}

// when HW needs Reset
void dev::Hardware::Init()
{
	m_memory.Init();
	m_display.Init();
	m_io.Init();
}


void dev::Hardware::AttachDebugFuncs(DebugFunc _debugFunc, DebugReqHandlingFunc _debugReqHandlingFunc)
{
	Debug = _debugFunc;
	DebugReqHandling = _debugReqHandlingFunc;
}

void dev::Hardware::SetDebugPortOutCallback(IO::DebugPortOutFunc _func)
{
	m_io.SetDebugPortOutCallback(std::move(_func));
}

auto dev::Hardware::CaptureRecorderState() -> RecorderState
{
	return {m_cpu.GetState(), m_memory.CaptureRecorderState(), m_io.GetState(),
		*m_io.GetPortsInData(), *m_io.GetPortsOutData(), m_display.GetState().update,
		m_keyboard.GetState(), m_timer, m_ay, m_aywrapper.GetState(), m_audio.GetState(), m_fdc.GetState()};
}

void dev::Hardware::ResetRecorder()
{
	m_timeline.Reset(CaptureRecorderState());
}

auto dev::Hardware::RecorderStatus() -> nlohmann::json
{
	return m_timeline.Status(m_debugAttached, IsRunning(), m_cpu.GetPC(), m_display.GetFrameNum());
}

bool dev::Hardware::MoveRecorder(std::string_view action, uint64_t targetId)
{
	if (IsRunning()) throw RecorderStateError("running");
	if (!m_debugAttached) throw RecorderStateError("not_attached");
	const auto cycles = GetTotalCycles(), frames = GetTotalFrames();
	if (!m_timeline.Move(action, [&](uint32_t address, uint8_t value) {
		if (address < Memory::MEMORY_GLOBAL_LEN) (*m_memory.GetStateP()->ramP)[address] = value;
		else m_fdc.RestoreByte(address - Memory::MEMORY_GLOBAL_LEN, value);
	}, targetId)) return false;
	const auto& state = m_timeline.Current();
	*m_cpu.GetStateP() = state.cpu;
	m_memory.RestoreRecorderState(state.memory);
	*m_io.GetStateP() = state.io;
	m_io.RestorePortSamples(state.portsIn, state.portsOut);
	m_display.GetStateP()->update = state.display;
	m_keyboard.Restore(state.keyboard);
	m_reconcileKeyboard = true;
	m_timer = state.timer; m_ay = state.ay; m_aywrapper.Restore(state.ayWrapper); m_audio.Restore(state.audio);
	m_fdc.Restore(state.fdc);
	m_cycleOffset = cycles - m_cpu.GetCC();
	m_frameOffset = frames - m_display.GetFrameNum();
	m_display.GetState().BuffUpdate(Display::BufferType::FRAME_BUFFER);
	m_display.GetStateP()->update = state.display;
	m_display.GetState().BuffUpdate(Display::BufferType::BACK_BUFFER);
	if (DebugReqHandling) DebugReqHandling(Req::INTERNAL_RECORDER_POSITION_CHANGED, {},
		m_cpu.GetStateP(), m_memory.GetStateP(), m_io.GetStateP(), m_display.GetStateP());
	const bool instruction = action == "seek" ? m_timeline.IsInstructionPosition(targetId)
		: action != "backFrame" && action != "forwardFrame";
	RecordStop(instruction ? "step" : "frameStep", {{"description", "Recorder restored historical state"}});
	return true;
}

// outputs true if the execution breaks
bool dev::Hardware::ExecuteInstruction()
{
	if (m_debugAttached) {
		m_timeline.Branch();
		if (m_reconcileKeyboard) {
			m_keyboard.Restore(m_hostKeyboard);
			m_timeline.Commit(CaptureRecorderState(), false, false);
			m_reconcileKeyboard = false;
		}
	}
	const bool wasHalted = m_cpu.GetHLTA();
	const auto frame = m_display.GetFrameNum();
	// mem debug init
	m_memory.DebugInit();
	do
	{
		m_display.Rasterize();
		m_cpu.ExecuteMachineCycle(m_display.IsIRQ());
		m_audio.Clock(2, m_io.GetBeeper());

	} while (!m_cpu.IsInstructionExecuted());

	// debug per instruction
	bool shouldBreak = m_debugAttached && Debug && Debug(m_cpu.GetStateP(), m_memory.GetStateP(), m_io.GetStateP(), m_display.GetStateP());

	if (m_memory.IsException())
	{
		m_memory.InitRamDiskMapping(); // reset RAM Disk mode collision
		dev::Log("ERROR: more than one RAM Disk has mapping enabled");
		if (!shouldBreak) RecordStop("exception", {
			{"exceptionCode", "ram_disk_mapping_collision"},
			{"description", "More than one RAM Disk has mapping enabled"}
		});
		shouldBreak = true;
	}
	if (m_debugAttached) {
		const auto& memory = m_memory.GetState().debug;
		for (int i = 0; i < memory.writeLen; ++i) {
			m_timeline.Write(memory.writeGlobalAddr[i], memory.beforeWrite[i], memory.write[i]);
		}
		// An already halted CPU can spin without retiring another instruction.
		// Waking from HLT through interrupt acknowledge and the injected RST is one transition.
		const bool retired = !wasHalted || !m_cpu.GetHLTA();
		m_timeline.Commit(CaptureRecorderState(), retired, frame != m_display.GetFrameNum());
	}
	if (shouldBreak) return true;

	ReqHandling(0ns);

	return false;
}

// TODO:
// 1. reload, reset, update the palette, and other non-hardware-initiated
//    operations have to reset the playback history
// 2. navigation. show data as data blocks in the disasm. take the list from the watchpoints
// 3. aggregation of consts, labels, funcs with default names

void dev::Hardware::Execution()
{
	while (m_status != Status::EXIT)
	{
		auto startCC = GetTotalCycles();
		auto startFrame = GetTotalFrames();
		auto startTime = std::chrono::system_clock::now();
		auto startFrameTime = std::chrono::system_clock::now();

		while (m_status == Status::RUN)
		{
			auto frameNum = m_display.GetFrameNum();

			do // rasterizes a frame
			{
				if (ExecuteInstruction())
				{
					Stop(false);
					break;
				};

			} while (m_status == Status::RUN && m_display.GetFrameNum() == frameNum);

			// vsync
			if (m_status == Status::RUN)
			{
				auto expectedEndFrameTime = startFrameTime + m_execDelays[static_cast<size_t>(m_execSpeed)];
				auto frameDuration = m_execDelays[static_cast<size_t>(m_execSpeed)];
				auto rasterizedFrameTime = std::chrono::system_clock::now();

				if (rasterizedFrameTime < expectedEndFrameTime){
					while (std::chrono::system_clock::now() < expectedEndFrameTime)
					{
						// Use smaller time slice for request handling
						ReqHandling(m_reqHandlingTime / 10);
					}
				}
				else{
					frameDuration = std::chrono::duration_cast<std::chrono::microseconds>(rasterizedFrameTime - startFrameTime);
				}

				if (frameDuration.count() > 0) {
					double duration = frameDuration.count();
					double expectedFrameDuration = m_execDelays[static_cast<size_t>(ExecSpeed::NORMAL)].count();
					auto speed = expectedFrameDuration / duration * 100.0;
					m_actualSpeedPercent = m_actualSpeedPercent * 0.9 + speed * 0.1;
				}
				startFrameTime += frameDuration;
			}
		}

		// print out the break statistics
		auto elapsedCC = GetTotalCycles() - startCC;
		if (elapsedCC) {
			auto elapsedFrames = GetTotalFrames() - startFrame;
			auto elapsedTime = (std::chrono::duration<int64_t, std::nano>)(std::chrono::system_clock::now() - startTime);
			double timeDurationSec = elapsedTime.count() / 1000000000.0;
			dev::Log("Break: elapsed cpu cycles: {}, elapsed frames: {}, elapsed seconds: {}", elapsedCC, elapsedFrames, timeDurationSec);
		}

		while (m_status == Status::STOP)
		{
			ReqHandling();
		}
	}

	// The emulation thread stops serving the request queue as soon as EXIT has
	// been processed, but late callers on other threads (e.g., ~Debugger on the
	// main thread after RunServerMode() has returned) can still push requests.
	// Keep draining the queue for a short grace period so those callers get a
	// response instead of blocking forever in Request()'s m_reqRes.pop().
	while (ReqHandling(m_exitGracePeriod)) {}
}

// IPC Interface Thread. It return when the request fulfilled
auto dev::Hardware::Request(const Req _req, const nlohmann::json& _dataJ)
-> Result<nlohmann::json>
{
	m_reqs.push({ _req, _dataJ });
	auto response = m_reqRes.pop();
	if (!response) return {};
	if (response->error) std::rethrow_exception(response->error);
	if (!response->handled) return {};
	return { std::move(response->data) };
}

// internal thread
bool dev::Hardware::ReqHandling(const std::chrono::duration<int64_t, std::nano> _waitTime)
{
	auto result = m_reqs.pop(_waitTime);
	if (!result) return false;

	const auto& [req, dataJ] = *result;

	nlohmann::json out;
	try {

	switch (req)
	{
	case Req::INTERNAL_BEGIN_SESSION:
		m_timeline.Touch();
		m_sessionId = ++nextSessionId;
		m_sessionStartCycles = GetTotalCycles();
		m_sessionStartFrames = GetTotalFrames();
		m_runStartCycles = m_sessionStartCycles;
		m_lastRunCycles = 0;
		m_sessionStartTime = std::chrono::steady_clock::now();
		if (DebugReqHandling) {
			DebugReqHandling(Req::INTERNAL_MARK_SCRIPT_OVERLAYS_UPDATED, {},
				m_cpu.GetStateP(), m_memory.GetStateP(), m_io.GetStateP(), m_display.GetStateP());
		}
		break;

	case Req::RUN:
		Run();
		break;

	case Req::STOP:
		Stop();
		break;

	case Req::IS_RUNNING:
		out = {
			{"isRunning", m_status == Status::RUN},
			};
		break;

	case Req::EXIT:
		m_status = Status::EXIT;
		break;

	case Req::RESET:
		Reset();
		break;

	case Req::RESTART:
		Restart();
		break;

	case Req::EXECUTE_INSTR:
		if (!ExecuteInstruction()) RecordStop("step");
		break;

	case Req::EXECUTE_FRAME:
		ExecuteFrameNoBreaks();
		RecordStop("frameStep");
		break;

	case Req::EXECUTE_FRAME_NO_BREAKS:
	{
		ExecuteFrameNoBreaks();
		RecordStop("frameStep");
		break;
	}
	case Req::GET_CC:
		out = {
			{"cc", m_cpu.GetCC() },
			};
		break;

	case Req::GET_STOP_RECORD:
		out = m_stopRecord;
		break;
	case Req::DEBUG_RECORDER_STATUS:
		out = RecorderStatus();
		break;
	case Req::DEBUG_RECORDER_MOVE:
	{
		if (IsRunning()) throw RecorderStateError("running");
		if (!m_debugAttached) throw RecorderStateError("not_attached");
		const auto action = dataJ.at("action").get<std::string>();
		if (action != "backFrame" && action != "forwardFrame" && action != "backInstruction" && action != "forwardInstruction"
			&& action != "backInstruction100" && action != "forwardInstruction100" && action != "seek")
			throw std::invalid_argument("unknown recorder action");
		if (dataJ.at("expectedRevision").get<uint64_t>() != m_timeline.Revision()) throw RecorderStateError("stale_revision");
		const bool moved = MoveRecorder(action, action == "seek" ? dataJ.at("targetId").get<uint64_t>() : 0);
		out = {{"moved", moved}, {"status", RecorderStatus()}};
		if (moved) out["stopSequence"] = m_stopSequence;
		break;
	}
	case Req::DEBUG_RECORDER_GET_STATE_RECORDED:
	case Req::DEBUG_RECORDER_GET_STATE_CURRENT:
	{
		const auto status = RecorderStatus();
		const auto count = status["frameCheckpoints"].get<size_t>();
		out = {{"states", req == Req::DEBUG_RECORDER_GET_STATE_RECORDED ? count
			: count - status["frameStepsForward"].get<size_t>()}};
		break;
	}
	case Req::DEBUG_RECORDER_PLAY_FORWARD:
	case Req::DEBUG_RECORDER_PLAY_REVERSE:
	{
		const int count = dataJ.at("frames").get<int>();
		if (count < 1 || count > 3000) throw std::invalid_argument("frames must be 1..3000");
		for (int i = 0; i < count; ++i) {
			if (!MoveRecorder(req == Req::DEBUG_RECORDER_PLAY_FORWARD ? "forwardFrame" : "backFrame")) break;
		}
		break;
	}
	case Req::DEBUG_RECORDER_SERIALIZE:
	case Req::DEBUG_RECORDER_DESERIALIZE:
		throw RecorderStateError("legacy_blob_unsupported");
	case Req::DEBUG_RECORDER_RESET:
		if (IsRunning()) throw RecorderStateError("running");
		if (!m_debugAttached) throw RecorderStateError("not_attached");
		ResetRecorder();
		break;

	case Req::GET_REGS:
		out = GetRegs();
		break;

	case Req::GET_REG_PC:
		out = {
			{"pc", m_cpu.GetPC() },
			};
		break;

	case Req::GET_RUSLAT_HISTORY:
		out = {
			{"data", m_io.GetRusLatHistory()},
			};
		break;

	case Req::GET_IO_PALETTE:
	{
		auto data = m_io.GetPalette();
		out = {
			{"low", data->low},
			{"hi", data->hi},
			};
		break;
	}
	case Req::GET_IO_PORTS:
	{
		auto data = m_io.GetPorts();
		out = {
			{"data", data->data},
			};
		break;
	}

	case Req::GET_IO_PALETTE_COMMIT_TIME:
	{
		auto data = m_io.GetPaletteCommitTime();
		out = {
			{"paletteCommitTime", data},
			};
		break;
	}

	case Req::SET_IO_PALETTE_COMMIT_TIME:
	{
		m_io.SetPaletteCommitTime(dataJ["paletteCommitTime"]);
		break;
	}

	case Req::GET_DISPLAY_BORDER_LEFT:
	{
		auto data = m_display.GetBorderLeft();
		out = {
			{"borderLeft", data},
			};
		break;
	}

	case Req::SET_DISPLAY_BORDER_LEFT:
	{
		m_display.SetBorderLeft(dataJ["borderLeft"]);
		break;
	}

	case Req::GET_DISPLAY_IRQ_COMMIT_PXL:
	{
		auto data = m_display.GetIrqCommitPxl();
		out = {
			{"irqCommitPxl", data},
			};
		break;
	}

	case Req::SET_DISPLAY_IRQ_COMMIT_PXL:
	{
		m_display.SetIrqCommitPxl(dataJ["irqCommitPxl"]);
		break;
	}

	case Req::SET_FRAME_MODE:
	{
		m_display.SetFrameMode(
			static_cast<Display::FrameMode>(dataJ["frameMode"].get<int>()));
		break;
	}

	case Req::SET_COLOR_FORMAT:
	{
		m_display.SetColorFormat(
			static_cast<Display::ColorFormat>(dataJ["colorFormat"].get<int>()));
		break;
	}

	case Req::GET_IO_DISPLAY_MODE:
		out = {
			{"data", m_io.GetDisplayMode()},
			};
		break;

	case Req::GET_BYTE_GLOBAL:
		out = GetByteGlobal(dataJ);
		break;

	case Req::GET_MEM:
		out = GetMem(dataJ);
		break;

	case Req::GET_BYTE_RAM:
		out = GetByte(dataJ, Memory::AddrSpace::RAM);
		break;

	case Req::GET_THREE_BYTES_RAM:
		out = Get3Bytes(dataJ, Memory::AddrSpace::RAM);
		break;

	case Req::GET_MEM_STRING_GLOBAL:
		out = GetMemString(dataJ);
		break;

	case Req::GET_WORD_STACK:
		out = GetWord(dataJ, Memory::AddrSpace::STACK);
		break;

	case Req::GET_STACK_SAMPLE:
		out = GetStackSample(dataJ);
		break;

	case Req::GET_DISPLAY_DATA:
		out = {
			{"rasterLine", m_display.GetRasterLine()},
			{"rasterPixel", m_display.GetRasterPixel()},
			{"frameNum", m_display.GetFrameNum()},
			};
		break;

	case Req::GET_MEMORY_MAPPING:
		out = {
			{"mapping", m_memory.GetState().update.mapping.data},
			{"ramdiskIdx", m_memory.GetState().update.ramdiskIdx},
			};
		break;

	case Req::GET_MEMORY_MAPPINGS:{
		auto mappingsP = m_memory.GetMappingsP();
		out = {{"ramdiskIdx", m_memory.GetState().update.ramdiskIdx}};
		for (auto i=0; i < Memory::RAM_DISK_MAX; i++) {
			out["mapping"+std::to_string(i)] = mappingsP[i].data;
		}
		break;
	}
	case Req::GET_GLOBAL_ADDR_RAM:
		out = {
			{"data", m_memory.GetGlobalAddr(dataJ["addr"], Memory::AddrSpace::RAM)}
			};
		break;

	case Req::GET_FDC_INFO: {
		auto info = m_fdc.GetFdcInfo();
		out = {
			{"drive", info.drive},
			{"side", info.side},
			{"track", info.track},
			{"lastS", info.lastS},
			{"wait", info.irq},
			{"cmd", info.cmd},
			{"rwLen", info.rwLen},
			{"position", info.position},
			};
		break;
	}

	case Req::GET_FDD_INFO: {
		auto info = m_fdc.GetFddInfo(dataJ["driveIdx"]);
		out = {
			{"path", info.path},
			{"updated", info.updated},
			{"reads", info.reads},
			{"writes", info.writes},
			{"mounted", info.mounted},
			};
		break;
	}

	case Req::GET_FDD_IMAGE:
		out = {
			{"data", m_fdc.GetFddImage(dataJ["driveIdx"])},
			};
		break;

	case Req::GET_STEP_OVER_ADDR:
		out = {
			{"data", GetStepOverAddr()},
			};
		break;

	case Req::GET_IO_PORTS_IN_DATA: [[fallthrough]];
	case Req::GET_IO_PORTS_OUT_DATA:
	{
		const auto portsData = req == Req::GET_IO_PORTS_IN_DATA
			? m_io.GetPortsInData()
			: m_io.GetPortsOutData();
		out = {
			{"bytes", nlohmann::json::binary_t(
				std::vector<uint8_t>(portsData->data.begin(), portsData->data.end()))},
			};
		break;
	}
	case Req::SET_MEM:
		m_memory.SetRam(dataJ["addr"], dataJ["data"]);
		break;

	case Req::SET_BYTE_GLOBAL:
	{
		const auto address = dataJ["addr"].get<GlobalAddr>();
		const auto value = dataJ["data"].get<uint8_t>();
		if (m_memory.GetByteGlobal(address) != value) {
			m_memory.SetByteGlobal(address, value);
			if (m_debugAttached) ResetRecorder();
		}
		break;
	}

	case Req::SET_CPU_SPEED:
	{
		int speed = dataJ["speed"];
		speed = std::clamp(speed, 0, int(sizeof(m_execDelays) - 1));
		m_execSpeed = static_cast<ExecSpeed>(speed);
		if (m_execSpeed == ExecSpeed::_20PERCENT) { m_audio.Mute(true); }
		else { m_audio.Mute(false); }
		break;
	}

	case Req::GET_HW_MAIN_STATS:
	{
		auto paletteP = m_io.GetPalette();

		out = {{"cc", m_cpu.GetCC()},
			{"rasterLine", m_display.GetRasterLine()},
			{"rasterPixel", m_display.GetRasterPixel()},
			{"frameCc", (m_display.GetRasterPixel() + m_display.GetRasterLine() * Display::FRAME_W) / 4},
			{"frameNum", m_display.GetFrameNum()},
			{"displayMode", m_io.GetDisplayMode()},
			{"scrollVert", m_display.GetScrollVert()},
			{"rusLat", (m_io.GetRusLatHistory() & 0b1000) != 0},
			{"inte", m_cpu.GetState().ints.inte},
			{"iff", m_cpu.GetState().ints.iff},
			{"hlta", m_cpu.GetState().ints.hlta},
			{"speedPercent", m_actualSpeedPercent},
			};
			for (int i=0; i < IO::PALETTE_LEN; i++ ){
				out["palette"+std::to_string(i)] = Display::VectorColorToArgb(paletteP->bytes[i]);
			}
		break;
	}
	case Req::GET_HARDWARE_STATS:
	{
		const auto uptimeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - m_sessionStartTime).count();
		const auto& memoryState = m_memory.GetState();
		const auto* palette = m_io.GetPalette();
		nlohmann::json drives = nlohmann::json::array();
		for (int driveIdx = 0; driveIdx < Fdc1793::DRIVES_MAX; ++driveIdx) {
			const auto drive = m_fdc.GetFddInfo(driveIdx);
			drives.push_back({
				{"mounted", drive.mounted},
				{"path", drive.path},
				{"updated", drive.updated}
			});
		}
		nlohmann::json paletteBytes = nlohmann::json::array();
		for (int index = 0; index < IO::PALETTE_LEN; ++index) paletteBytes.push_back(palette->bytes[index]);
		out = {
			{"sessionId", SafeCounter(m_sessionId)},
			{"uptimeMs", SafeCounter(static_cast<uint64_t>(uptimeMs))},
			{"cpuCycles", SafeCounter(GetTotalCycles() - m_sessionStartCycles)},
			{"lastRunCycles", SafeCounter(m_lastRunCycles)},
			{"rasterPixel", m_display.GetRasterPixel()},
			{"rasterLine", m_display.GetRasterLine()},
			{"frameCycles", (m_display.GetRasterPixel() + m_display.GetRasterLine() * Display::FRAME_W) / 4},
			{"frameNumber", SafeCounter(GetTotalFrames() - m_sessionStartFrames)},
			{"displayMode", m_io.GetDisplayMode()},
			{"scrollVertical", m_display.GetScrollVert()},
			{"rusLat", (m_io.GetRusLatHistory() & 0b1000) != 0},
			{"inte", m_cpu.GetState().ints.inte},
			{"iff", m_cpu.GetState().ints.iff},
			{"hlta", m_cpu.GetState().ints.hlta},
			{"palette", std::move(paletteBytes)},
			{"ramDisk", {
				{"index", memoryState.update.ramdiskIdx},
				{"mapping", memoryState.update.mapping.data}
			}},
			{"fdc", {
				{"selectedDrive", m_fdc.GetSelectedDrive()},
				{"drives", std::move(drives)}
			}}
		};
		break;
	}
	case Req::SET_IO_PALETTE_ENTRY:
		if (m_status == Status::RUN) throw std::runtime_error("palette mutation requires stopped hardware");
		m_io.SetPaletteEntry(dataJ["index"], dataJ["hwColor"]);
		out = {{"index", dataJ["index"]}, {"hwColor", dataJ["hwColor"]}};
		break;
	case Req::DISMOUNT_FDD:
	{
		if (m_status == Status::RUN) throw std::runtime_error("FDD mutation requires stopped hardware");
		const int drive = dataJ["driveIdx"];
		if (m_fdc.GetFddInfo(drive).mounted) {
			m_fdc.Dismount(drive);
			if (m_debugAttached) ResetRecorder();
		}
		out = {{"driveIdx", dataJ["driveIdx"]}, {"mounted", false}};
		break;
	}
	case Req::IS_MEMROM_ENABLED:
		out = {
			{"data", m_memory.IsRomEnabled() },
			};
		break;

	case Req::KEY_HANDLING:
	{
		const bool preserve = m_debugAttached && m_timeline.Browsing();
		const auto recordedKeyboard = m_keyboard.GetState();
		if (preserve) m_keyboard.Restore(m_hostKeyboard);
		auto op = m_io.GetKeyboard().KeyHandling(
			dataJ["scancode"], dataJ["action"]);
		m_hostKeyboard = m_keyboard.GetState();
		if (preserve) m_keyboard.Restore(recordedKeyboard);

		if (op == Keyboard::Operation::RESET) {
			Reset();
		}
		else if (op == Keyboard::Operation::RESTART) {
			Restart();
		}
		else if (m_debugAttached && !preserve) m_timeline.Commit(CaptureRecorderState(), false, false);
		break;
	}
	case Req::GET_SCROLL_VERT:
		out = {
			{"scrollVert", m_display.GetScrollVert()}
			};
		break;

	case Req::LOAD_FDD:
		m_fdc.Mount(dataJ["driveIdx"], dataJ["data"], dataJ["path"]);
		break;

	case Req::RESET_UPDATE_FDD:
		m_fdc.ResetUpdate(dataJ["driveIdx"]);
		break;

	case Req::RUN_HEADLESS:
		out = RunHeadless(dataJ);
		break;

	case Req::DEBUG_ATTACH:
		if (m_debugAttached != dataJ["data"].get<bool>() && DebugReqHandling) {
			DebugReqHandling(Req::INTERNAL_RESET_TRACE_HISTORY, {},
				m_cpu.GetStateP(), m_memory.GetStateP(), m_io.GetStateP(), m_display.GetStateP());
		}
		if (m_debugAttached != dataJ["data"].get<bool>()) {
			m_debugAttached = dataJ["data"];
			ResetRecorder();
			m_fdc.SetJournal(m_debugAttached ? Fdc1793::Journal([this](uint32_t address, uint8_t before, uint8_t after) {
				m_timeline.Write(Memory::MEMORY_GLOBAL_LEN + address, before, after);
			}) : Fdc1793::Journal{});
		}
		break;

	case Req::LOAD_ROM:
	{
		auto data = dataJ["data"].get<std::vector<uint8_t>>();
		int addr = dataJ.value("addr", 0);
		bool autorun = dataJ.value("autorun", false);
		Stop();
		m_memory.SetRam(addr, data);
		Restart();
		if (DebugReqHandling) {
			DebugReqHandling(Req::INTERNAL_REAPPLY_MEMORY_EDITS, {},
				m_cpu.GetStateP(), m_memory.GetStateP(), m_io.GetStateP(), m_display.GetStateP());
		}
		if (m_debugAttached) ResetRecorder();
		if (autorun) Run();
		break;
	}

	case Req::MOUNT_FDD:
	{
		auto data = dataJ["data"].get<std::vector<uint8_t>>();
		int driveIdx = dataJ.value("driveIdx", 0);
		std::string path = dataJ.value("path", std::string(""));
		bool autoBoot = dataJ.value("autoBoot", false);
		data.resize(FDD_SIZE, 0);
		m_fdc.Mount(driveIdx, data, path);
		if (m_debugAttached) ResetRecorder();
		if (autoBoot) {
			Reset();
			Run();
		}
		break;
	}

	default:
		if (DebugReqHandling) {
			out = DebugReqHandling(req, dataJ, m_cpu.GetStateP(), m_memory.GetStateP(), m_io.GetStateP(), m_display.GetStateP());
		} else {
			m_reqRes.emplace({{}, nullptr, false});
			return true;
		}
	}
	if (m_debugAttached) {
		switch (req) {
		case Req::SET_MEM: case Req::SET_IO_PALETTE_COMMIT_TIME:
		case Req::SET_DISPLAY_BORDER_LEFT: case Req::SET_DISPLAY_IRQ_COMMIT_PXL: case Req::SET_IO_PALETTE_ENTRY:
		case Req::LOAD_FDD: case Req::RESET_UPDATE_FDD:
		case Req::DEBUG_MEMORY_EDIT_ADD: case Req::DEBUG_MEMORY_EDIT_RESTORE:
		case Req::RUN_HEADLESS:
			ResetRecorder(); break;
		case Req::DEBUG_RESET:
			if (dataJ.value("resetRecorder", false)) ResetRecorder();
			break;
		default: break;
		}
	}

	}
	catch (...) {
		m_reqRes.emplace({{}, std::current_exception(), false});
		return true;
	}

	m_reqRes.emplace({std::move(out), nullptr, true});
	return true;
}

void dev::Hardware::Reset()
{
	m_cycleOffset += m_cpu.GetCC();
	m_frameOffset += m_display.GetFrameNum();
	Init();
	m_cpu.Reset();
	m_display.Reset();
	m_audio.Reset();
	if (m_debugAttached) ResetRecorder();
	if (DebugReqHandling) {
		DebugReqHandling(Req::INTERNAL_CANCEL_CODE_PERF_SAMPLES, {},
			m_cpu.GetStateP(), m_memory.GetStateP(), m_io.GetStateP(), m_display.GetStateP());
		DebugReqHandling(Req::INTERNAL_RESET_TRACE_HISTORY, {},
			m_cpu.GetStateP(), m_memory.GetStateP(), m_io.GetStateP(), m_display.GetStateP());
	}
}

void dev::Hardware::Restart()
{
	m_cycleOffset += m_cpu.GetCC();
	m_frameOffset += m_display.GetFrameNum();
	m_cpu.Reset();
	m_display.Reset();
	m_audio.Reset();
	m_memory.Restart();
	if (m_debugAttached) ResetRecorder();
	if (DebugReqHandling) {
		DebugReqHandling(Req::INTERNAL_CANCEL_CODE_PERF_SAMPLES, {},
			m_cpu.GetStateP(), m_memory.GetStateP(), m_io.GetStateP(), m_display.GetStateP());
		DebugReqHandling(Req::INTERNAL_RESET_TRACE_HISTORY, {},
			m_cpu.GetStateP(), m_memory.GetStateP(), m_io.GetStateP(), m_display.GetStateP());
	}
}

void dev::Hardware::Stop(bool _record)
{
	m_timeline.Touch();
	if (m_status == Status::RUN) m_lastRunCycles = GetTotalCycles() - m_runStartCycles;
	m_status = Status::STOP;
	m_audio.Pause(true);
	if (DebugReqHandling) {
		DebugReqHandling(Req::INTERNAL_INVALIDATE_TRACE_LOG_FILTER, {},
			m_cpu.GetStateP(), m_memory.GetStateP(), m_io.GetStateP(), m_display.GetStateP());
	}
	if (_record) RecordStop("pause");
}

void dev::Hardware::RecordStop(const std::string& _reason, const nlohmann::json& _trigger)
{
	m_stopRecord = {
		{"sequence", ++m_stopSequence},
		{"reason", _reason},
		{"pc", m_cpu.GetPC()},
		{"globalInstructionAddress", m_memory.GetGlobalAddr(m_cpu.GetPC(), Memory::AddrSpace::RAM)}
	};
	for (const auto& [key, value] : _trigger.items()) m_stopRecord[key] = value;
}

// to continue execution
void dev::Hardware::Run()
{
	m_timeline.Touch();
	if (m_status != Status::RUN) m_runStartCycles = GetTotalCycles();
	m_status = Status::RUN;
	m_audio.Pause(false);
}

auto dev::Hardware::GetRegs() const
-> nlohmann::json
{
	auto& cpuState = m_cpu.GetState();
	nlohmann::json out {
		{"cc", cpuState.cc },
		{"pc", cpuState.regs.pc.word },
		{"sp", cpuState.regs.sp.word },
		{"af", cpuState.regs.psw.af.word },
		{"bc", cpuState.regs.bc.word },
		{"de", cpuState.regs.de.word },
		{"hl", cpuState.regs.hl.word },
		{"ints", cpuState.ints.data },
		{"m", m_memory.GetByte(cpuState.regs.hl.word, Memory::AddrSpace::RAM)}
	};
	return out;
}

auto dev::Hardware::GetByteGlobal(const nlohmann::json _globalAddrJ)
-> nlohmann::json
{
	GlobalAddr globalAddr = _globalAddrJ["globalAddr"];
	uint8_t val = m_memory.GetRam()->at(globalAddr);
	nlohmann::json out = {
		{"data", val}
	};
	return out;
}

auto dev::Hardware::GetMem(const nlohmann::json _dataJ)
-> nlohmann::json
{
	const auto addr = _dataJ["addr"].get<uint64_t>();
	const auto len = _dataJ["len"].get<uint64_t>();
	if (len == 0 || addr >= Memory::MEMORY_GLOBAL_LEN ||
		len > Memory::MEMORY_GLOBAL_LEN - addr) {
		throw std::out_of_range("GET_MEM range is outside global memory");
	}

	const auto* ram = m_memory.GetRam();
	std::vector<uint8_t> data(ram->begin() + addr, ram->begin() + addr + len);
	return {
		{"addr", addr},
		{"data", std::move(data)}
	};
}

auto dev::Hardware::GetByte(const nlohmann::json _addrJ, const Memory::AddrSpace _addrSpace)
-> nlohmann::json
{
	Addr addr = _addrJ["addr"];
	nlohmann::json out = {
		{"data", m_memory.GetByte(addr, _addrSpace)}
	};
	return out;
}

auto dev::Hardware::Get3Bytes(const nlohmann::json _addrJ, const Memory::AddrSpace _addrSpace)
-> nlohmann::json
{
	Addr addr = _addrJ["addr"];
	auto data = m_memory.GetByte(addr, _addrSpace) |
		m_memory.GetByte(addr + 1, _addrSpace) << 8 |
		m_memory.GetByte(addr + 2, _addrSpace) << 16;

	nlohmann::json out = {
		{"data", data }
	};
	return out;
}

static constexpr int BYTES_IN_LINE = 16;
static constexpr int CHARS_IN_LINE = BYTES_IN_LINE; // 1 char per byte
static constexpr int HEX_LEN = 3;
static constexpr int HEX_CHARS_IN_LINE = BYTES_IN_LINE * HEX_LEN; // FF and space
static constexpr int SPACE_LEN = 1;
static constexpr int NEWLINE_LEN = 1;
static constexpr int EOF_LEN = 1;
static constexpr int LINES_MAX = 16;
static const int LINE_LEN_MAX = HEX_CHARS_IN_LINE + 1 + CHARS_IN_LINE + NEWLINE_LEN;

static char hex_data[LINE_LEN_MAX * LINES_MAX + EOF_LEN] = { 0 };

auto dev::Hardware::GetMemString(const nlohmann::json _dataJ)
-> nlohmann::json
{
	GlobalAddr globalAddr = _dataJ["addr"];
	Addr len = _dataJ["len"];
	len = len > 255 ? 255 : len;
	int char_idx = 0;
	int line_len = len < BYTES_IN_LINE ? len : BYTES_IN_LINE;

	for (Addr addrOffset = 0; addrOffset < len; addrOffset++)
	{
		auto c = m_memory.GetByteGlobal(globalAddr + addrOffset);
		int x = addrOffset % BYTES_IN_LINE;
		int y = addrOffset / BYTES_IN_LINE;

		// hex
		int hex_idx = LINE_LEN_MAX * y + x * HEX_LEN;
		uint8_t l = c & 0x0F;
		uint8_t h = (c >> 4) & 0x0F;
		hex_data[hex_idx] = h < 10 ? ('0' + h) : ('A' + h - 10);
		hex_data[hex_idx + 1] = l < 10 ? ('0' + l) : ('A' + l - 10);
		hex_data[hex_idx + 2] = ' ';

		if (x == 0)
		{
			// a break between hex and chars
			hex_data[LINE_LEN_MAX * y + HEX_LEN * line_len] = ' ';
		}

		// char
		char_idx = LINE_LEN_MAX * y + HEX_LEN * line_len + SPACE_LEN + x;
		hex_data[char_idx] = c > 31 && c < 127 ? (char)c : '.';

		// newline
		if (x == LINE_LEN_MAX - 1){
			int newline_idx = LINE_LEN_MAX * y + HEX_CHARS_IN_LINE + 1 + CHARS_IN_LINE;
			hex_data[newline_idx] = '\n';
		}
	}

	// end of file
	hex_data[char_idx + 1] = '\0';

	nlohmann::json out = {
		{"data", hex_data },
	};
	return out;
}

auto dev::Hardware::GetWord(const nlohmann::json _addrJ, const Memory::AddrSpace _addrSpace)
-> nlohmann::json
{
	Addr addr = _addrJ["addr"];
	auto data = m_memory.GetByte(addr + 1, _addrSpace) << 8 | m_memory.GetByte(addr, _addrSpace);

	nlohmann::json out = {
		{"data", data}
	};
	return out;
}

auto dev::Hardware::GetStackSample(const nlohmann::json _addrJ)
-> nlohmann::json
{
	Addr addr = _addrJ["addr"];
	nlohmann::json out = nlohmann::json::object();
	for (int offset = -10; offset <= 10; offset += 2) {
		auto lowAddr = static_cast<Addr>(addr + offset);
		auto highAddr = static_cast<Addr>(lowAddr + 1);
		auto word = m_memory.GetByte(highAddr, Memory::AddrSpace::STACK) << 8 |
			m_memory.GetByte(lowAddr, Memory::AddrSpace::STACK);
		out[std::to_string(offset)] = word;
	}
	return out;
}

auto dev::Hardware::GetRam() const
-> const Memory::Ram*
{
	return m_memory.GetRam();
}

// IPC Interface Thread. Non-blocking reading.
auto dev::Hardware::GetFrame(const bool _vsync)
-> std::pair<const dev::Display::FrameBuffer*, dev::Display::FrameModeRegion>
{
	return m_display.GetFrame(_vsync);
}

void dev::Hardware::ExecuteFrameNoBreaks()
{
	auto frameNum = m_display.GetFrameNum();
	do {
		ExecuteInstruction();
	} while (m_display.GetFrameNum() == frameNum);
}

auto dev::Hardware::RunHeadless(const nlohmann::json& _dataJ) -> nlohmann::json
{
	const bool haltExit = _dataJ.value("haltExit", false);
	const uint64_t maxFrames = _dataJ.value("maxFrames", uint64_t(0));
	const uint64_t maxCycles = _dataJ.value("maxCycles", uint64_t(0));
	const auto keySteps = _dataJ.value("keySteps", nlohmann::json::array());
	const bool stopAtSequenceEnd = !keySteps.empty() && !haltExit && maxFrames == 0 && maxCycles == 0;
	auto step = keySteps.begin();
	uint64_t stepStart = 0;
	uint64_t stepCycles = 0;
	const auto applyKeys = [this](const nlohmann::json& keys, KeyAction action) {
		for (const auto& key : keys) {
			m_keyboard.KeyHandling(key.get<int>(), static_cast<int>(action));
		}
	};

	const auto startCC = m_cpu.GetCC();
	const auto startFrame = m_display.GetFrameNum();

	while (true) {
		if (step != keySteps.end()) {
			const auto elapsed = m_cpu.GetCC() - startCC;
			if (stepCycles != 0 && elapsed - stepStart >= stepCycles) {
				applyKeys((*step)["keys"], KeyAction::KEY_UP);
				++step;
				stepCycles = 0;
				if (step == keySteps.end() && stopAtSequenceEnd) break;
			}
			if (step != keySteps.end() && stepCycles == 0) {
				stepStart = elapsed;
				stepCycles = (*step)["cycles"].get<uint64_t>();
				applyKeys((*step)["keys"], KeyAction::KEY_DOWN);
			}
		}

		// Execute one instruction
		m_memory.DebugInit();
		do {
			m_display.Rasterize();
			m_cpu.ExecuteMachineCycle(m_display.IsIRQ());
			m_audio.Clock(2, m_io.GetBeeper());
		} while (!m_cpu.IsInstructionExecuted());

		// Check halt
		if (haltExit && m_cpu.GetHLTA()) break;

		// Check cycle limit
		if (maxCycles > 0 && (m_cpu.GetCC() - startCC) >= maxCycles) break;

		// Check frame limit
		if (maxFrames > 0 && (m_display.GetFrameNum() - startFrame) >= maxFrames) break;
	}
	if (step != keySteps.end()) applyKeys((*step)["keys"], KeyAction::KEY_UP);

	auto elapsedCC = m_cpu.GetCC() - startCC;
	auto elapsedFrames = m_display.GetFrameNum() - startFrame;

	return {
		{"cc", elapsedCC},
		{"frames", elapsedFrames},
		{"halted", m_cpu.GetHLTA()},
		{"pc", m_cpu.GetPC()},
		{"sp", m_cpu.GetSP()},
		{"af", m_cpu.GetPSW()},
		{"bc", m_cpu.GetBC()},
		{"de", m_cpu.GetDE()},
		{"hl", m_cpu.GetHL()}
	};
}

auto dev::Hardware::GetStepOverAddr()
-> const Addr
{
	auto pc = m_cpu.GetPC();
	auto sp = m_cpu.GetSP();
	auto opcode = m_memory.GetByte(pc);

	auto im_addr = m_memory.GetByte(pc + 2) << 8 | m_memory.GetByte(pc + 1);
	auto next_pc = pc + CpuI8080::GetInstrLen(opcode);

	switch (CpuI8080::GetInstrType(opcode))
	{
	case CpuI8080::OPTYPE_JMP:
		return im_addr;
	case CpuI8080::OPTYPE_RET:
		return m_memory.GetByte(sp + 1, Memory::AddrSpace::STACK) << 8 | m_memory.GetByte(sp, Memory::AddrSpace::STACK);
	case CpuI8080::OPTYPE_PCH:
		return m_cpu.GetHL();
	case CpuI8080::OPTYPE_RST:
		return opcode - CpuI8080::OPCODE_RST0;
	default:
		switch (opcode)
		{
		case CpuI8080::OPCODE_JNZ:
			return m_cpu.GetFlagZ() ? next_pc : im_addr;
		case CpuI8080::OPCODE_JZ:
			return m_cpu.GetFlagZ() ? im_addr : next_pc;
		case CpuI8080::OPCODE_JNC:
			return m_cpu.GetFlagC() ? next_pc : im_addr;
		case CpuI8080::OPCODE_JC:
			return m_cpu.GetFlagC() ? im_addr : next_pc;
		case CpuI8080::OPCODE_JPO:
			return m_cpu.GetFlagP() ? next_pc : im_addr;
		case CpuI8080::OPCODE_JPE:
			return m_cpu.GetFlagP() ? im_addr : next_pc;
		case CpuI8080::OPCODE_JP:
			return m_cpu.GetFlagS() ? next_pc : im_addr;
		case CpuI8080::OPCODE_JM:
			return m_cpu.GetFlagS() ? im_addr : next_pc;
		default:
			break;
		}
	}
	return next_pc;
}

void dev::Hardware::StopForScript(Id scriptId)
{
	Stop(false);
	RecordStop("script", {{"scriptId", scriptId}, {"description", "Lua script requested a stop"}});
}