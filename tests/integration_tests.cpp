#include <iostream>
#include <cstring>
#include <vector>
#include <memory>

#include "core/hardware.h"
#include "utils/utils.h"

static int tests_run = 0;
static int tests_passed = 0;
static int tests_failed = 0;

#define ASSERT_EQ(a, b) do { \
    tests_run++; \
    if ((a) == (b)) { tests_passed++; } \
    else { \
        tests_failed++; \
        std::cerr << "FAIL: " << #a << " == " << #b \
                  << " (got " << (int)(a) << " != " << (int)(b) << ")" \
                  << " at " << __FILE__ << ":" << __LINE__ << std::endl; \
    } \
} while(0)

#define ASSERT_TRUE(cond) do { \
    tests_run++; \
    if (cond) { tests_passed++; } \
    else { \
        tests_failed++; \
        std::cerr << "FAIL: " << #cond \
                  << " at " << __FILE__ << ":" << __LINE__ << std::endl; \
    } \
} while(0)

struct TestHW {
    std::unique_ptr<dev::Hardware> hw;
    std::vector<uint8_t> portOutputs;

    TestHW() : hw(std::make_unique<dev::Hardware>("", "", true)) {
        hw->SetDebugPortOutCallback([this](uint8_t port, uint8_t value) {
            portOutputs.push_back(value);
        });
    }

    void loadAndRun(const std::vector<uint8_t>& rom, bool haltExit,
                    uint64_t maxFrames = 0, uint64_t maxCycles = 0)
    {
        nlohmann::json setMemJ = {{"addr", 0}, {"data", rom}};
        hw->Request(dev::Hardware::Req::SET_MEM, setMemJ);
        hw->Request(dev::Hardware::Req::RESTART);

        nlohmann::json headlessJ = {
            {"haltExit", haltExit},
            {"maxFrames", maxFrames},
            {"maxCycles", maxCycles}
        };
        auto result = hw->Request(dev::Hardware::Req::RUN_HEADLESS, headlessJ);
        if (result) resJ = *result;
    }

    nlohmann::json resJ;
};

static void test_video_output_timing() {
    auto memory = std::make_unique<dev::Memory>("", "", true);
    dev::Keyboard keyboard;
    dev::TimerI8253 timer;
    TurboSound ay;
    auto fdc = std::make_unique<dev::Fdc1793>();
    dev::IO io(keyboard, *memory, timer, ay, *fdc);
    auto display = std::make_unique<dev::Display>(*memory, io);
    display->SetFrameMode(dev::Display::FrameMode::FULL);
    display->SetColorFormat(dev::Display::ColorFormat::ABGR);
    while (display->GetRasterLine() == 0) display->Rasterize();
    io.SetPaletteEntry(3, 0xae);
    io.PortOut(0x0c, 4);
    display->Rasterize();
    display->Rasterize();
    io.PortOut(0x02, 0x13);
    display->Rasterize();
    ASSERT_TRUE(io.GetDisplayMode());
    display->Rasterize();
    display->Rasterize();

    const auto* line = display->GetFrame(false).first->data() + dev::Display::FRAME_W;
    ASSERT_EQ(line[18], dev::Display::VectorColorToArgb(0));
    ASSERT_EQ(line[19], dev::Display::VectorColorToArgb(4));
    ASSERT_EQ(line[32 + 39], dev::Display::VectorColorToArgb(4));
    ASSERT_EQ(line[32 + 40], dev::Display::VectorColorToArgb(0xae));
}

static void test_fdc_busy() {
    using Port = dev::Fdc1793::Port;
    auto fdc = std::make_unique<dev::Fdc1793>();
    fdc->Mount(0, std::vector<uint8_t>(FDD_SIZE), "test");
    fdc->Write(Port::SYSTEM, 0x04);
    fdc->Write(Port::DATA, 3);
    fdc->Write(Port::COMMAND, 0x10);
    const auto seeking = fdc->GetState();
    ASSERT_TRUE((fdc->Read(Port::STATUS) & 0x99) == 1);
    ASSERT_TRUE((fdc->Read(Port::STATUS) & 0x99) == 0);
    ASSERT_EQ(fdc->Read(Port::TRACK), 3);
    fdc->Restore(seeking);
    ASSERT_TRUE((fdc->Read(Port::STATUS) & 1) == 1);

    fdc->Write(Port::COMMAND, 0x00);
    fdc->Read(Port::READY);
    ASSERT_TRUE((fdc->Read(Port::STATUS) & 1) == 0);
    fdc->Write(Port::COMMAND, 0x00);
    fdc->Write(Port::COMMAND, 0xd0);
    ASSERT_TRUE((fdc->Read(Port::STATUS) & 1) == 0);

    fdc->Write(Port::SECTOR, 1);
    fdc->Write(Port::COMMAND, 0x80);
    ASSERT_TRUE((fdc->Read(Port::STATUS) & 3) == 3);
    ASSERT_TRUE((fdc->Read(Port::STATUS) & 3) == 3);
    for (int i = 0; i < FDD_SECTOR_LEN; ++i) fdc->Read(Port::DATA);
    ASSERT_TRUE((fdc->Read(Port::STATUS) & 3) == 0);
}

static void test_turbosound_ports() {
    TestHW t;
    t.loadAndRun({
        0x3E, 0x0E, 0xD3, 0x15,  // Default chip, register 14
        0x3E, 0xFF, 0xD3, 0x14,
        0x3E, 0xFF, 0xD3, 0x15,  // Second chip
        0x3E, 0x0E, 0xD3, 0x15,
        0x3E, 0xFE, 0xD3, 0x14,
        0x3E, 0x0F, 0xD3, 0x15,  // Leave second chip on register 15
        0x3E, 0xFE, 0xD3, 0x15,
        0xDB, 0x14, 0xD3, 0xED,
        0x3E, 0xFF, 0xD3, 0x15,
        0xDB, 0x15, 0xD3, 0xED,
        0x3E, 0x0E, 0xD3, 0x15,
        0xDB, 0x14, 0xD3, 0xED,
        0x76
    }, true);
    const std::vector<uint8_t> expected{0xFF, 0x0F, 0xFE};
    ASSERT_TRUE(t.portOutputs == expected);
}

static void test_turbosound_audio() {
    TurboSound ay;
    AYWrapper wrapper(ay);
    auto enableChannel = [&]() {
        ay.Write(1, 7);
        ay.Write(0, 0x3F);
        ay.Write(1, 8);
        ay.Write(0, 15);
    };
    enableChannel();
    ASSERT_EQ(wrapper.Clock(14), 1.0f / 3);
    ay.Write(1, 0xFF);
    enableChannel();
    ASSERT_EQ(wrapper.Clock(14), 2.0f / 3);
    wrapper.Reset();
    ASSERT_EQ(wrapper.Clock(1), 0.0f);
    ASSERT_EQ(wrapper.Clock(14), 0.0f);
}

// Test: Simple HLT
static void test_hlt_basic() {
    TestHW t;
    t.loadAndRun({ 0x76 }, true); // HLT
    ASSERT_TRUE(t.resJ["halted"].get<bool>());
    ASSERT_EQ(t.resJ["pc"].get<uint16_t>(), 0x0000);
}

// Test: NOP + HLT
static void test_nop_hlt() {
    TestHW t;
    t.loadAndRun({ 0x00, 0x00, 0x00, 0x76 }, true); // NOP NOP NOP HLT
    ASSERT_TRUE(t.resJ["halted"].get<bool>());
    ASSERT_EQ(t.resJ["pc"].get<uint16_t>(), 0x0003);
}

// Test: Port 0xED output captures values correctly
static void test_port_output() {
    TestHW t;
    // MVI A,0x42; OUT 0xED; MVI A,0x00; OUT 0xED; HLT
    t.loadAndRun({ 0x3E, 0x42, 0xD3, 0xED, 0x3E, 0x00, 0xD3, 0xED, 0x76 }, true);
    ASSERT_TRUE(t.resJ["halted"].get<bool>());
    ASSERT_EQ(t.portOutputs.size(), (size_t)2);
    ASSERT_EQ(t.portOutputs[0], 0x42);
    ASSERT_EQ(t.portOutputs[1], 0x00);
}

// Test: Arithmetic produces correct register state
static void test_arithmetic() {
    TestHW t;
    // MVI A,10; MVI B,20; ADD B; HLT
    t.loadAndRun({ 0x3E, 0x0A, 0x06, 0x14, 0x80, 0x76 }, true);
    auto af = t.resJ["af"].get<uint16_t>();
    uint8_t a = af >> 8;
    ASSERT_EQ(a, 0x1E); // 10 + 20 = 30
}

// Test: Memory store and load via STA/LDA
static void test_memory_sta_lda() {
    TestHW t;
    // MVI A,0x77; STA 0x5000; MVI A,0x00; LDA 0x5000; HLT
    t.loadAndRun({
        0x3E, 0x77,
        0x32, 0x00, 0x50,
        0x3E, 0x00,
        0x3A, 0x00, 0x50,
        0x76
    }, true);
    auto af = t.resJ["af"].get<uint16_t>();
    uint8_t a = af >> 8;
    ASSERT_EQ(a, 0x77);
}

// Test: CALL/RET subroutine
static void test_call_ret() {
    TestHW t;
    // LXI SP,0x100; CALL 0x0010; OUT 0xED; HLT
    // (0x0010): MVI A,0x55; RET
    std::vector<uint8_t> rom(0x20, 0x00); // 32 bytes zeroed
    // Main code at 0x0000
    rom[0x00] = 0x31; rom[0x01] = 0x00; rom[0x02] = 0x01; // LXI SP, 0x100
    rom[0x03] = 0xCD; rom[0x04] = 0x10; rom[0x05] = 0x00; // CALL 0x0010
    rom[0x06] = 0xD3; rom[0x07] = 0xED;                    // OUT 0xED
    rom[0x08] = 0x76;                                       // HLT
    // Subroutine at 0x0010
    rom[0x10] = 0x3E; rom[0x11] = 0x55;                    // MVI A, 0x55
    rom[0x12] = 0xC9;                                       // RET

    t.loadAndRun(rom, true);
    ASSERT_TRUE(t.resJ["halted"].get<bool>());
    ASSERT_EQ(t.portOutputs.size(), (size_t)1);
    ASSERT_EQ(t.portOutputs[0], 0x55);
}

// Test: Loop with counter counts correctly
static void test_loop_counter() {
    TestHW t;
    // MVI B,5; MVI A,0
    // loop: ADD B; DCR B; JNZ loop; OUT 0xED; HLT
    // Expected: A = 5+4+3+2+1 = 15 = 0x0F
    t.loadAndRun({
        0x06, 0x05,         // MVI B, 5
        0x3E, 0x00,         // MVI A, 0
        // loop (addr 4):
        0x80,               // ADD B
        0x05,               // DCR B
        0xC2, 0x04, 0x00,   // JNZ 0x0004
        0xD3, 0xED,         // OUT 0xED
        0x76                // HLT
    }, true);
    ASSERT_EQ(t.portOutputs.size(), (size_t)1);
    ASSERT_EQ(t.portOutputs[0], 0x0F);
}

// Test: Run for N frames (cycle limit based)
static void test_run_frames() {
    TestHW t;
    // Infinite loop
    t.loadAndRun({ 0xC3, 0x00, 0x00 }, false, 3, 0); // JMP 0x0000, run 3 frames
    auto frames = t.resJ["frames"].get<uint64_t>();
    ASSERT_EQ(frames, (uint64_t)3);
}

// Test: Run for N cycles
static void test_run_cycles() {
    TestHW t;
    // NOP loop
    t.loadAndRun({ 0x00, 0xC3, 0x00, 0x00 }, false, 0, 100); // NOP; JMP 0
    auto cc = t.resJ["cc"].get<uint64_t>();
    ASSERT_TRUE(cc >= 100);
}

// Test: Stack push/pop preserves values
static void test_push_pop() {
    TestHW t;
    // LXI SP,0x100; LXI B,0xABCD; PUSH B; POP D; MOV A,D; OUT 0xED; MOV A,E; OUT 0xED; HLT
    t.loadAndRun({
        0x31, 0x00, 0x01,   // LXI SP, 0x100
        0x01, 0xCD, 0xAB,   // LXI B, 0xABCD
        0xC5,                // PUSH B
        0xD1,                // POP D
        0x7A,                // MOV A, D
        0xD3, 0xED,          // OUT 0xED
        0x7B,                // MOV A, E
        0xD3, 0xED,          // OUT 0xED
        0x76                 // HLT
    }, true);
    ASSERT_EQ(t.portOutputs.size(), (size_t)2);
    ASSERT_EQ(t.portOutputs[0], 0xAB); // D (high byte)
    ASSERT_EQ(t.portOutputs[1], 0xCD); // E (low byte)
}

int main()
{
    test_hlt_basic();
    test_nop_hlt();
    test_port_output();
    test_video_output_timing();
    test_fdc_busy();
    test_turbosound_ports();
    test_turbosound_audio();
    test_arithmetic();
    test_memory_sta_lda();
    test_call_ret();
    test_loop_counter();
    test_run_frames();
    test_run_cycles();
    test_push_pop();

    std::cout << "Integration Tests: " << tests_passed << "/" << tests_run << " passed";
    if (tests_failed > 0) {
        std::cout << " (" << tests_failed << " FAILED)";
    }
    std::cout << std::endl;
    return (tests_failed == 0) ? 0 : 1;
}
