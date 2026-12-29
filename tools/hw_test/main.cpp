// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_hw_test: drives the hardware register blocks (runtime/hw/dsp.cpp, vi.cpp, exi.cpp,
// hollywood.cpp, mmio.cpp, si.cpp) through register sequences, with a made-up scheduler, guest
// memory and stand-ins for everything around them (GX, the disc, IOS, audio output, the native
// mixers). Each check gives the value Dolphin or the C4b note expects:
//  * DSP: the boot ROM greeting once the halt bit is clear, the mailbox read order, boot ROM
//    answers, a microcode boot into the AX stand-in, the AX mail states and yield delay, the
//    control register (write-1-to-clear, reset, init code, busy and assert bits);
//  * ARAM DMA (GameCube and Wii) and the audio DMA (latch, AID, blocks left, buffer ends, stop);
//  * AI streaming: counter rates, SCRESET, AIINT, the interrupt as the counter reaches AIIT,
//    the DMA rate bit;
//  * VI: field rates of the preset and of NTSC, PAL and 480p timings, beam positions, display
//    interrupt matching and masking, reset, POFF/CLRPOFF, the restart on a timing write;
//  * EXI: the IPL device (SRAM, RTC, UART, RTC flags, font) through immediate transfers and DMA,
//    CSR write-1-to-clear, EXT, chip select, TCINT, DMA outside RAM;
//  * Hollywood: the IPC control register, the Broadway flag, ack/reply timing, IPC_IsReady,
//    the mask write's reset; PI/MI/mmio dispatch by block and width; SI registers;
//  * the native layers' check of a game's function by its hash (cpu/code_shape.h).
// Usage: run recomparch_hw_test with no arguments. Every check that fails is printed, and the
// exit status is zero only when there were no failures.
#include "platform/save_file.h"
#include "notices.h"
#include "hw/hw.h"
#include "hw/dsp.h"
#include "hw/gba_core.h"
#include "audio/dsp_lle/dsp_lle.h"
#include "audio/mic_in.h"
#include "config.h"
#include "input/gamepad.h"
#include "input/gba_mapping.h"
#include "input/gc_adapter.h"
#include "input/gc_mapping.h"
#include "input/mapping.h"
#include "ios/disc.h"
#include "ios/ios.h"
#include "platform/input.h"
#include "platform/net.h"
#include "platform/platform.h"
#include "save_backup.h"
#include "sha256.h"
#include "cpu/code_shape.h"
#include "cpu/cpu.h"
#include "cpu/ppc_context.h"
#include "dolphin_flags.h"
#include "gx/video.h"
#include "gx/xfb_yuyv.h"
#include "hw/gci_folder.h"
#include "hw/old_card.h"
#include "kernel/memory.h"
#include "kernel/pause_gate.h"
#include "kernel/scheduler.h"
#include "kernel/threads.h"
#include "../test_harness/test_harness.h"
#include "../test_harness/end_asked.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <format>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

extern uint32_t g_viFieldCount;   // (hw/vi.cpp)

// ================================================================== stand-ins
// ---- program state the linked files read
uint8_t* g_base = nullptr;
bool g_isGameCube = true;
GuestThread* g_curThread = nullptr;
Config g_config;
VideoConfig g_videoConfig;
int g_audioRepeats = 0;
uint32_t g_framesPresented = 0;
std::atomic<bool> g_pauseRequested{ false };
volatile uint32_t g_interpPC = 0;
std::atomic<uint32_t> g_efbPokeStaged{ 0 };
// the shared variables the recompiled code and the runtime both see (cpu/ppc_context.h)
static volatile uint32_t s_irqPending = 0;
static uint32_t s_pipeN = 0;
static uint8_t s_pipeBuf[PPC_PIPE_STAGE + 8];
// (in member order: the interrupt flag, then the command port's staging count and bytes)
extern "C" PPCGuestVars g_ppcGuest{ &s_irqPending, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &s_pipeN, s_pipeBuf };
// what the linked files define but no header declares
uint32_t VI_GetXFBAddrTop();
uint32_t VI_GetXFBAddrBottom();
bool IPC_IsReady();
void IPC_ClearX1();

// ---- a made-up timebase and scheduler: events run in time order as the test moves time on
static uint64_t s_now = 1'000'000;
uint64_t Timebase_Now() { return s_now; }
static std::atomic<uint32_t> s_speed{ 100 };   // the player's Game speed in percent
uint32_t Timebase_Speed() { return s_speed; }
void Timebase_SetSpeed(uint32_t percent) { s_speed = percent; }
struct SchedEvent
{
    const char* name;
    SchedCallback cb;
};
static std::vector<SchedEvent> s_events;
struct Scheduled
{
    uint64_t at, seq;
    int event;
    uint64_t userdata;
};
static std::vector<Scheduled> s_queue;
static uint64_t s_seq = 0;
static std::map<std::string, std::vector<uint64_t>> s_scheduledAt;   // Sched_ScheduleAt times by event name
int Sched_RegisterEvent(const char* name, SchedCallback cb, bool)
{
    s_events.push_back({ name, cb });
    return (int)s_events.size() - 1;
}
void Sched_ScheduleAt(int event, uint64_t tb, uint64_t userdata)
{
    if (event < 0) return;
    s_scheduledAt[s_events[event].name].push_back(tb);
    s_queue.push_back({ tb, s_seq++, event, userdata });
}
void Sched_ScheduleIn(int event, uint64_t ticks, uint64_t userdata)
{
    if (event < 0) return;
    s_queue.push_back({ s_now + ticks, s_seq++, event, userdata });
}
void Sched_Cancel(int event)
{
    s_queue.erase(std::remove_if(s_queue.begin(), s_queue.end(), [&](const Scheduled& s) { return s.event == event; }),
                  s_queue.end());
}
void Sched_WakeIdle() {}
static void (*s_pollHook)() = nullptr;
void Sched_AddPollHook(void (*hook)()) { s_pollHook = hook; }
// A late run: the next run of the event with this name happens s_lateBy ticks after its time
// (once; then on time again). A host that falls behind runs scheduler events late, and the
// code must not drift with it
static const char* s_lateName = nullptr;
static uint64_t s_lateBy = 0;
static void RunNextLate(const char* name, uint64_t ticks)
{
    s_lateName = name;
    s_lateBy = ticks;
}
// when a queued event runs: its time, plus the lateness if it is the one to run late
static uint64_t RunsAt(const Scheduled& s)
{
    return s.at + (s_lateName && !strcmp(s_events[s.event].name, s_lateName) ? s_lateBy : 0);
}
// moves time on by `ticks`, running every event that comes due on the way, in order
static void RunFor(uint64_t ticks)
{
    const uint64_t end = s_now + ticks;
    for (;;)
    {
        auto next = std::min_element(s_queue.begin(), s_queue.end(), [](const Scheduled& a, const Scheduled& b) {
            return RunsAt(a) != RunsAt(b) ? RunsAt(a) < RunsAt(b) : a.seq < b.seq;
        });
        if (next == s_queue.end() || RunsAt(*next) > end) break;
        const Scheduled e = *next;
        const uint64_t at = RunsAt(e);
        s_queue.erase(next);
        if (at != e.at) s_lateName = nullptr;   // (late once)
        if (at > s_now) s_now = at;
        s_events[e.event].cb(e.userdata, (int64_t)(at - e.at));
    }
    s_now = end;
}
// whether an event of this name is scheduled
static bool Pending(const char* name)
{
    for (const Scheduled& s : s_queue)
        if (!strcmp(s_events[s.event].name, name)) return true;
    return false;
}
// how many runs of an event of this name are scheduled
static int QueuedCount(const char* name)
{
    int n = 0;
    for (const Scheduled& s : s_queue)
        if (!strcmp(s_events[s.event].name, name)) n++;
    return n;
}

// ---- the PI's interrupt check (kernel/threads.cpp)
static int s_irqUpdates = 0;
void Irq_Update() { s_irqUpdates++; }

// ---- GX, the command port and the EFB window: recorded
static std::vector<std::string> s_trace;   // what the stand-in blocks saw, in order
uint16_t CP_Read16(uint32_t off) { return (uint16_t)(0x1000 + off); }
void CP_Write16(uint32_t off, uint16_t v) { s_trace.push_back(std::format("CP w {:x} {:04x}", off, v)); }
uint16_t PE_Read16(uint32_t off) { return (uint16_t)(0x2000 + off); }
void PE_Write16(uint32_t off, uint16_t v) { s_trace.push_back(std::format("PE w {:x} {:04x}", off, v)); }
uint32_t DI_Read32(uint32_t off) { return 0xD1000000 | off; }
void DI_Write32(uint32_t off, uint32_t v) { s_trace.push_back(std::format("DI w {:x} {:08x}", off, v)); }
void GPFifo_Write8(uint8_t v) { s_trace.push_back(std::format("FIFO8 {:02x}", v)); }
void GPFifo_Write16(uint16_t v) { s_trace.push_back(std::format("FIFO16 {:04x}", v)); }
void GPFifo_Write32(uint32_t v) { s_trace.push_back(std::format("FIFO32 {:08x}", v)); }
void GPFifo_WriteBytes(const uint8_t*, uint32_t n) { s_trace.push_back(std::format("FIFO bytes {}", n)); }
uint32_t EFB_Read32(uint32_t ea) { return ea ^ 0x5A5A5A5A; }
void EFB_Write32(uint32_t ea, uint32_t v) { s_trace.push_back(std::format("EFB w {:08x} {:08x}", ea, v)); }
void EFB_FlushPokesNow() {}
static int s_fifoResets = 0;
void GX_ResetFifo() { s_fifoResets++; }
void GX_NoteWptrRead(uint32_t) {}
void GX_CatchUpToBreakpoint() {}
void DI_Init() {}
void GX_Init() {}
// the XFB each field shows (hw/vi.cpp OutputField), recorded while s_showAtVI is on
static bool s_showAtVI = false;
struct ShownField
{
    uint32_t addr, w, stride, h, screen;
    bool operator==(const ShownField&) const = default;
};
static std::vector<ShownField> s_shownFields;
bool Render_PresentsAtVI() { return s_showAtVI; }
bool Render_LateXfbOutput() { return false; }
void Render_PresentRamXFB(uint32_t, uint32_t, uint32_t) {}
void Render_PresentVIXFB(uint32_t addr, uint32_t w, uint32_t stride, uint32_t h, uint32_t screen)
{
    s_shownFields.push_back({ addr, w, stride, h, screen });
}
void Achievements_OnFrame() {}
void FifoRec_OnFrame() {}
void Gecko_RunFrame() {}

// ---- IOS (hollywood.cpp's partner): requests and updates recorded
static std::vector<uint32_t> s_iosRequests;
static int s_iosUpdates = 0;
void IOS_EnqueueRequest(uint32_t addr) { s_iosRequests.push_back(addr); }
void IOS_UpdateIPC() { s_iosUpdates++; }

// ---- the native report and crash helpers (mmio.cpp)
void NativeReport_Mmio(int, bool) {}
void NativeReport_Lowered(int, bool) {}
void NativeReport_DspReg(uint32_t, bool, bool, bool) {}
void NativeReport_AiReg(uint32_t, bool) {}
int Crash_GuestCallers(uint32_t*, int) { return 0; }
void Crash_DumpContext(const PPCContext&) {}

// ---- audio: what the audio DMA hands the output
struct Push
{
    const uint8_t* p;
    uint32_t bytes, rate;
};
static std::vector<Push> s_pushes;
void AudioOut_PushDSP(const uint8_t* p, uint32_t bytes, uint32_t rate) { s_pushes.push_back({ p, bytes, rate }); }

// ---- the DSP at the instruction level: never started here (no game wants it)
bool DSPLLE_Init(bool) { return false; }
uint16_t DSPLLE_ReadMailHigh(bool) { return 0; }
uint16_t DSPLLE_ReadMailLow(bool) { return 0; }
void DSPLLE_WriteMailHigh(uint16_t) {}
void DSPLLE_WriteMailLow(uint16_t) {}
uint16_t DSPLLE_ReadControl() { return 0; }
uint16_t DSPLLE_WriteControl(uint16_t v) { return v; }
void DSPLLE_Update(int) {}
int DSPLLE_RunAhead(int, int, bool (*)()) { return 0; }
bool DSPLLE_Waiting() { return true; }
std::string DSPLLE_DebugLine() { return {}; }
int DSPLLE_GameProgramCount() { return 0; }
uint64_t Platform_PerfCounter() { return 0; }
uint64_t Platform_PerfFrequency() { return 1; }
void Platform_SleepMs(uint32_t) {}

// ---- the disc, IOS's NAND folder, save backups, settings (exi.cpp's memory cards)
static const uint8_t s_discHeader[0x440] = { 'Z', 'H', 'B', 'E', '0', '1' };   // (a made-up game: its memory card folder is USA/Card A)
const uint8_t* Disc_Header() { return s_discHeader; }
const std::string& Disc_DataDir()
{
    static const std::string none;
    return none;
}
const std::string& IOS_NandRoot()
{
    static const std::string root = NewRunFolder("recomparch_hw_test").string();
    return root;
}
void SaveBackup_Before(const std::filesystem::path&) {}
void Notice_Post(NoticeKind, const std::string&, const std::string&) {}
bool DolphinValue_For(const std::string&, uint32_t, uint32_t&) { return false; }

// ---- input: no controller, no microphone, no GBA, no network (si.cpp, exi.cpp)
bool Mapping_InputActive() { return false; }
const ControllerKind& GcPad_Kind()
{
    static const ControllerKind k{};
    return k;
}
Mapping Mapping_InUse(const ControllerKind&, int) { return Mapping{}; }
float Mapping_Value(const ControllerKind&, const Mapping&, const char*) { return 0.0f; }
MicIn* MicIn_Open(uint32_t, void (*)(void*, const int16_t*, size_t), void*) { return nullptr; }
void MicIn_Close(MicIn*) {}
// (one GameCube controller, in port 3: SI channel 2)
bool Gamepad_FromAdapter(int) { return false; }
void Gamepad_Poll(int, GamepadState& out) { out = GamepadState{}; }
bool Gamepad_RumbleAllowed() { return false; }
uint16_t Gamepad_RumbleStrength(int motor) { return (uint16_t)motor; }
PadType Gamepad_Type(int port) { return port == 2 ? PadType::GameCube : PadType::None; }
uint16_t GbaPad_Keys(int) { return 0; }
bool GcAdapter_PortConnected(int, bool*) { return false; }
bool GcAdapter_Read(int, GcAdapterPad&, GcAdapterPad&) { return false; }
void GcAdapter_SetRumble(int, bool) {}
bool GcMapping_Override(int, uint8_t[12]) { return false; }
bool GcMapping_PortConnected(int port) { return port == 2; }
void Pad_SetRumble(int, uint16_t, uint16_t) {}
// ---- the link cable's network, made up (TestGbaLink): who connects next to the first port, and what they
// answer. The calls come from the program's waiting thread and from the test's.
struct TcpListener { bool clock; };
struct TcpSocket { bool gone; std::string answer; };   // gone: it has closed its end again
static std::mutex s_netLock;
static std::deque<TcpSocket> s_netCallers;
static int s_netOpen = 0, s_netTaken = 0;
TcpListener* Tcp_Listen(uint16_t port) { return new TcpListener{ port == 0xc10c }; }
void Tcp_CloseListener(TcpListener* l) { delete l; }
TcpSocket* Tcp_Accept(TcpListener* l)
{
    std::lock_guard g(s_netLock);
    if (l->clock || s_netCallers.empty()) return nullptr;
    auto* s = new TcpSocket(s_netCallers.front());
    s_netCallers.pop_front();
    s_netOpen++, s_netTaken++;
    return s;
}
void Tcp_Close(TcpSocket* s)
{
    std::lock_guard g(s_netLock);
    s_netOpen -= s != nullptr;
    delete s;
}
int Tcp_Recv(TcpSocket* s, void* buf, size_t size, int)
{
    std::lock_guard g(s_netLock);
    if (s->gone) return -1;
    const size_t n = std::min(size, s->answer.size());
    std::memcpy(buf, s->answer.data(), n);
    s->answer.erase(0, n);
    return (int)n;
}
int Tcp_Send(TcpSocket* s, const void*, size_t)
{
    std::lock_guard g(s_netLock);
    if (s->gone) return -1;
    s->answer = std::string("\x00\x04\x00", 3);   // (a GBA's ID and status)
    return 1;
}
// The integrated GBA (hw/gba_core.h): none, unless the SI test turns on its stand-in, a GBA
// that counts the link cable commands it gets and answers each with a GBA's ID and status
struct GbaCore::Impl {};
GbaCore::GbaCore(int) {}
GbaCore::~GbaCore() = default;
static bool s_gbaStub = false;
static int s_gbaCommands = 0;
GbaCore* GbaCores::Get(int, uint64_t)
{
    static GbaCore core(0);
    return s_gbaStub ? &core : nullptr;
}
void GbaCore::SyncJoybus(uint64_t, uint16_t) {}
void GbaCore::SendJoybusCommand(uint64_t, uint64_t, const uint8_t*, uint16_t) { s_gbaCommands++; }
int GbaCore::GetJoybusResponse(uint8_t* out)
{
    out[0] = 0x00;   // (a GBA: ID 0004, status 0)
    out[1] = 0x04;
    out[2] = 0x00;
    return 3;
}

// ---- the microcode stand-ins the DSP hands over to
static int s_axResets = 0;
static uint32_t s_axCrc = 0;
static std::vector<std::pair<uint32_t, uint16_t>> s_axLists;
void AX_Reset() { s_axResets++; }
void AX_SetUCodeCRC(uint32_t crc) { s_axCrc = crc; }
void AX_ProcessCommandList(uint32_t addr, uint16_t size) { s_axLists.push_back({ addr, size }); }
static int s_ucodeSaves = 0;
void DspUcode_Save(const uint8_t*, uint32_t, uint16_t) { s_ucodeSaves++; }
const char* DSPZelda_Version(uint32_t) { return nullptr; }
void DSPZelda_Start(uint32_t) {}
DSPZeldaResult DSPZelda_HandleMail(uint32_t) { return DSPZeldaResult::None; }

// ================================================================== helpers
static uint32_t PiCause() { return PI_Read32(0x00); }
// a mail from the CPU to the DSP, both halves
static void SendMail(uint32_t m)
{
    DSP_Write16(0x00, (uint16_t)(m >> 16));
    DSP_Write16(0x02, (uint16_t)m);
}
// the DSP's next mail, high half first (that order takes it)
static uint32_t ReadMail()
{
    const uint32_t hi = DSP_Read16(0x04);
    return hi << 16 | DSP_Read16(0x06);
}
static uint16_t Ctl() { return DSP_Read16(0x0A); }
constexpr uint16_t kHalt = 1 << 2, kAid = 1 << 3, kAidMask = 1 << 4, kAram = 1 << 5, kAramMask = 1 << 6,
                   kDsp = 1 << 7, kDspMask = 1 << 8, kDmaState = 1 << 9, kInitCode = 1 << 10, kInit = 1 << 11;
// the control register with the DSP running (init kept set), every interrupt acknowledged, and
// these masks
static void SetCtl(uint16_t masks) { DSP_Write16(0x0A, (uint16_t)(kInit | masks | kAid | kAram | kDsp)); }

// Dolphin's Ector CRC (Common/Hash.cpp HashEctor), to name the expected boot CRC
static uint32_t RefEctor(const uint8_t* d, size_t n)
{
    uint32_t c = 0;
    for (size_t i = 0; i < n; i++)
    {
        c ^= d[i];
        c = (c << 3) | (c >> 29);
    }
    return c;
}

// the boot ROM's upload mails for the four-byte microcode at 0x10000 (start pc 0x10)
static void BootTestUcode()
{
    for (uint32_t m : { 0x80F3A001u, 0x00010000u, 0x80F3A002u, 4u, 0x80F3C002u, 0x0000u, 0x80F3D001u, 0x0010u })
        SendMail(m);
}

// ================================================================== DSP
static void TestDspMail()
{
    std::printf("DSP: mailboxes and the boot ROM\n");
    // halted after DSP_Init: the mailbox doesn't advance
    CHECK(DSP_Read16(0x04) == 0x0000);
    CHECK((Ctl() & kHalt) && (Ctl() & kInit));   // 0x0804 at power-on (Dolphin DSPHLE::Initialize)
    DSP_Write16(0x0A, kInit);                    // halt off, init still set
    CHECK(DSP_Read16(0x04) == 0x8071);           // the boot ROM's greeting 0x8071FEED
    CHECK(DSP_Read16(0x06) == 0xFEED);
    CHECK(DSP_Read16(0x04) == 0x0071);           // taken: bit 31 off, the old bits stay
    CHECK(DSP_Read16(0x06) == 0xFEED);
    // a mail that is no boot parameter is answered 0xFEEE + its low half (ROMUCode::HandleMail)
    SendMail(0x12345678);
    CHECK(DSP_Read16(0x00) == 0x1234);           // the CPU's mailbox as written, taken
    CHECK(ReadMail() == 0xFEEE5678);
    SendMail(0x80001111);
    CHECK(DSP_Read16(0x00) == 0x0000);           // 0x8000 with bit 31 dropped: taken
    CHECK(DSP_Read16(0x02) == 0x1111);
    CHECK(ReadMail() == 0xFEEE1111);
}

static void TestDspBoot()
{
    std::printf("DSP: a microcode boot into the AX stand-in, AX mails\n");
    // the microcode: four bytes in RAM, Ector CRC 0x000014E0
    const uint8_t code[4] = { 1, 2, 3, 4 };
    std::memcpy(PhysPtr(0x10000), code, 4);
    CHECK(RefEctor(code, 4) == 0x000014E0);
    SetCtl(kDspMask);
    PI_Write32(0x04, INT_CAUSE_DSP);
    BootTestUcode();
    CHECK(s_axCrc == 0x000014E0);
    CHECK(s_axResets == 1);
    CHECK(s_ucodeSaves == 1);
    CHECK(LogContains("AX stand-in"));
    // DSP_INIT with the DSP interrupt (AXUCode::InitializeShared)
    CHECK(Ctl() & kDsp);
    CHECK(PiCause() & INT_CAUSE_DSP);
    CHECK(HW_PIInterruptPending());
    CHECK(ReadMail() == 0xDCD10000);
    SetCtl(kDspMask);   // acknowledged
    CHECK(!(Ctl() & kDsp));
    CHECK(!(PiCause() & INT_CAUSE_DSP));

    // a command list: its size, its address; DSP_YIELD after 2500 GameCube CPU cycles in ticks
    // + 50 (as old: 2500 * 40500000 / 486000000 + 50 = 258 ticks)
    SendMail(0xBABE0040);
    SendMail(0x00020000);
    CHECK(s_axLists.size() == 1 && s_axLists[0].first == 0x00020000 && s_axLists[0].second == 0x40);
    RunFor(257);
    CHECK(!(Ctl() & kDsp));
    RunFor(1);
    CHECK(Ctl() & kDsp);
    CHECK(ReadMail() == 0xDCD10002);
    SetCtl(kDspMask);
    // task mail 0 (resume): DSP_RESUME with an interrupt, back to the list size
    SendMail(0xCDD10000);
    CHECK(Ctl() & kDsp);
    CHECK(ReadMail() == 0xDCD10001);
    SetCtl(kDspMask);
    // another list, then task 3 (continue): nothing pushed, the next list size is taken
    SendMail(0xBABE0020);
    SendMail(0x00030000);
    RunFor(300);
    CHECK(ReadMail() == 0xDCD10002);
    SetCtl(kDspMask);
    SendMail(0xCDD10003);
    CHECK(DSP_Read16(0x04) == 0x5CD1);   // (no new mail: the last one without bit 31)
    LogClear();
    SendMail(0xBABE0010);
    CHECK(!LogContains("expected a command list size"));
    SendMail(0x00040000);
    RunFor(300);
    CHECK(ReadMail() == 0xDCD10002);
    SetCtl(kDspMask);
    // task 1 (new microcode): the game's ten boot mails, then DSP_RESUME (as old: AX stays)
    SendMail(0xCDD10001);
    for (int i = 0; i < 9; i++) SendMail(0x80F3A001 + i);
    CHECK(!(Ctl() & kDsp));
    SendMail(0x80F3D001);
    CHECK(Ctl() & kDsp);
    CHECK(ReadMail() == 0xDCD10001);
    CHECK(LogContains("AX stand-in stays"));
    SetCtl(kDspMask);
    // a mail that isn't a list size: warned about
    LogClear();
    SendMail(0x11112222);
    CHECK(LogContains("expected a command list size"));
    // task 2 (reset) after a list: the boot ROM again, its greeting waiting
    SendMail(0xBABE0010);
    SendMail(0x00050000);
    RunFor(300);
    CHECK(ReadMail() == 0xDCD10002);
    SetCtl(kDspMask);
    SendMail(0xCDD10002);
    CHECK(ReadMail() == 0x8071FEED);
}

static void TestDspControl()
{
    std::printf("DSP: control register\n");
    // into AX again, a list so a delayed DSP_YIELD is pending, then a reset through the control
    // register: the mails and the pending interrupt are dropped (B-C4b-2), only the greeting
    BootTestUcode();
    CHECK(ReadMail() == 0xDCD10000);
    SetCtl(kDspMask);
    SendMail(0xBABE0010);
    SendMail(0x00060000);
    CHECK(Pending("DSPInt"));
    DSP_Write16(0x0A, (uint16_t)(kInit | kDspMask | 1));   // reset
    CHECK(!Pending("DSPInt"));
    RunFor(1000);
    CHECK(!(Ctl() & kDsp));
    CHECK(!(Ctl() & 1));        // the reset bit isn't kept
    CHECK(ReadMail() == 0x8071FEED);
    CHECK(DSP_Read16(0x04) == 0x0071);   // nothing else queued
    // the CPU's interrupt to the DSP reads back 0 (as old)
    DSP_Write16(0x0A, (uint16_t)(kInit | 2));
    CHECK(!(Ctl() & 2));
    // init 1 -> 0: the init microcode (0x80544348), CTL_INIT_CODE for 130 ticks
    DSP_Write16(0x0A, 0);
    CHECK(Ctl() & kInitCode);
    CHECK(ReadMail() == 0x80544348);
    RunFor(129);
    CHECK(Ctl() & kInitCode);
    RunFor(1);
    CHECK(!(Ctl() & kInitCode));
    // write 1 to clear: a pending DSP interrupt stays through a write with 0 there
    DSP_PushMail(0x11110000, true, 0);
    CHECK(Ctl() & kDsp);
    DSP_Write16(0x0A, kDspMask);
    CHECK(Ctl() & kDsp);
    DSP_Write16(0x0A, (uint16_t)(kDspMask | kDsp));
    CHECK(!(Ctl() & kDsp));
    (void)ReadMail();
    // a mail behind another with an interrupt: raised when the one in front is read
    DSP_PushMail(0x22220000, false, 0);
    DSP_PushMail(0x33330000, true, 0);
    CHECK(!(Ctl() & kDsp));
    CHECK(ReadMail() == 0x22220000);
    CHECK(Ctl() & kDsp);
    CHECK(ReadMail() == 0x33330000);
    SetCtl(0);
    // a delayed interrupt: raised after its delay
    DSP_PushMail(0x44440000, true, 40);
    RunFor(39);
    CHECK(!(Ctl() & kDsp));
    RunFor(1);
    CHECK(Ctl() & kDsp);
    (void)ReadMail();
    SetCtl(0);
}

// A reset or an init 1 -> 0 write with the three interrupt bits 0 (the SDK and libogc write them
// so, to acknowledge nothing) still leaves the DSP interrupt down: the microcode change drops it
// (B-C4b-2), and the write must not bring it back from the register as it was before
static void TestDspResetDropsIrq()
{
    std::printf("DSP: reset and init writes drop a raised DSP interrupt\n");
    PI_Write32(0x04, INT_CAUSE_DSP);
    // reset: CTL_DSP raised (a mail with an interrupt, not acknowledged), masked in
    SetCtl(kDspMask);
    DSP_PushMail(0x55550000, true, 0);
    CHECK((Ctl() & kDsp) && (PiCause() & INT_CAUSE_DSP));
    DSP_Write16(0x0A, (uint16_t)(kInit | kDspMask | 1));
    CHECK(!(Ctl() & kDsp));
    CHECK(!(PiCause() & INT_CAUSE_DSP));
    CHECK(ReadMail() == 0x8071FEED);   // (only the boot ROM's greeting is left)
    // the other pending bits keep write 1 to clear through a reset: ARAM (a Wii ARAM DMA
    // finishes at once) stays with a 0 written there, and goes with a 1
    SetCtl(kDspMask | kAramMask);
    g_isGameCube = false;
    DSP_Write32(0x20, 0x1000);
    DSP_Write32(0x24, 0x800);
    DSP_Write32(0x28, 32);
    g_isGameCube = true;
    DSP_PushMail(0x66660000, true, 0);
    CHECK((Ctl() & kDsp) && (Ctl() & kAram));
    DSP_Write16(0x0A, (uint16_t)(kInit | kDspMask | kAramMask | 1));
    CHECK(!(Ctl() & kDsp));
    CHECK(Ctl() & kAram);
    CHECK(PiCause() & INT_CAUSE_DSP);   // (ARAM's, still pending)
    DSP_Write16(0x0A, (uint16_t)(kInit | kDspMask | kAramMask | kAram));
    CHECK(!(Ctl() & kAram));
    CHECK(!(PiCause() & INT_CAUSE_DSP));
    CHECK(ReadMail() == 0x8071FEED);
    // init 1 -> 0: the same, CTL_DSP raised before the write
    SetCtl(kDspMask);
    DSP_PushMail(0x77770000, true, 0);
    CHECK((Ctl() & kDsp) && (PiCause() & INT_CAUSE_DSP));
    DSP_Write16(0x0A, kDspMask);
    CHECK(!(Ctl() & kDsp));
    CHECK(!(PiCause() & INT_CAUSE_DSP));
    CHECK(ReadMail() == 0x80544348);   // (the init microcode's mail)
    RunFor(200);
    SetCtl(0);
}

// Each of AID, ARAM and DSP pending with its mask clear leaves the PI's DSP cause low; setting
// the mask (the bit above it) raises it
static void TestDspIntMasks()
{
    std::printf("DSP: the interrupt masks gate the PI's DSP cause\n");
    PI_Write32(0x04, INT_CAUSE_DSP);
    // DSP: a mail with an interrupt
    SetCtl(0);
    DSP_PushMail(0x12340000, true, 0);
    CHECK(Ctl() & kDsp);
    CHECK(!(PiCause() & INT_CAUSE_DSP));
    DSP_Write16(0x0A, (uint16_t)(kInit | kDspMask));
    CHECK(PiCause() & INT_CAUSE_DSP);
    (void)ReadMail();
    SetCtl(0);
    CHECK(!(PiCause() & INT_CAUSE_DSP));
    // ARAM: a Wii ARAM DMA finishes at once
    g_isGameCube = false;
    DSP_Write32(0x20, 0x1000);
    DSP_Write32(0x24, 0x800);
    DSP_Write32(0x28, 32);
    g_isGameCube = true;
    CHECK(Ctl() & kAram);
    CHECK(!(PiCause() & INT_CAUSE_DSP));
    DSP_Write16(0x0A, (uint16_t)(kInit | kAramMask));
    CHECK(PiCause() & INT_CAUSE_DSP);
    SetCtl(0);
    CHECK(!(PiCause() & INT_CAUSE_DSP));
    // AID: 25 ticks after the audio DMA starts
    DSP_Write16(0x30, 0x0000);
    DSP_Write16(0x32, 0x4000);
    DSP_Write16(0x36, 0x8000 | 10);
    RunFor(25);
    CHECK(Ctl() & kAid);
    CHECK(!(PiCause() & INT_CAUSE_DSP));
    DSP_Write16(0x0A, (uint16_t)(kInit | kAidMask));
    CHECK(PiCause() & INT_CAUSE_DSP);
    DSP_Write16(0x36, 0);
    SetCtl(0);
    CHECK(!(PiCause() & INT_CAUSE_DSP));
}

static void TestAram()
{
    std::printf("DSP: ARAM DMA\n");
    uint8_t* aram = DSP_ARAM();
    auto dma = [](uint32_t mm, uint32_t ar, uint32_t count) {
        DSP_Write32(0x20, mm);
        DSP_Write32(0x24, ar);
        DSP_Write32(0x28, count);   // (the low half starts it)
    };
    SetCtl(kAramMask);
    for (int i = 0; i < 64; i++) *PhysPtr(0x1000 + i) = (uint8_t)(0xA0 + i);
    // main memory to ARAM: busy for 246 CPU cycles per 32 bytes (64 bytes: 492 / 12 = 41 ticks)
    dma(0x1000, 0x100, 64);
    CHECK(aram[0x100] == 0xA0 && aram[0x13F] == 0xDF);
    CHECK(Ctl() & kDmaState);
    DSP_Write16(0x0A, (uint16_t)(kInit | kAramMask));   // the busy bit survives a write
    CHECK(Ctl() & kDmaState);
    RunFor(40);
    CHECK((Ctl() & kDmaState) && !(Ctl() & kAram));
    RunFor(1);
    CHECK(!(Ctl() & kDmaState) && (Ctl() & kAram));
    CHECK(PiCause() & INT_CAUSE_DSP);
    SetCtl(kAramMask);
    // the registers moved on by the length, the count keeps only its direction
    CHECK(DSP_Read32(0x20) == 0x1040 && DSP_Read32(0x24) == 0x140 && DSP_Read32(0x28) == 0);
    // ARAM to main memory
    dma(0x2000, 0x100, 0x80000000u | 32);
    CHECK(*PhysPtr(0x2000) == 0xA0 && *PhysPtr(0x201F) == 0xBF);
    RunFor(100);
    SetCtl(kAramMask);
    // addresses repeat every 64 MiB
    dma(0x1020, 0x04000400, 32);
    CHECK(aram[0x400] == 0xC0);
    RunFor(100);
    // past the 16 MiB: reads give zeros, writes go nowhere
    std::memset(PhysPtr(0x3000), 0x77, 32);
    dma(0x3000, 0x01000000, 0x80000000u | 32);
    CHECK(*PhysPtr(0x3000) == 0 && *PhysPtr(0x301F) == 0);
    RunFor(100);
    const uint8_t before = aram[0];
    dma(0x1000, 0x01000000, 32);
    CHECK(aram[0] == before);
    RunFor(100);
    // AR_INFO in mode 4: a write below 4 MiB lands 4 MiB higher too
    DSP_Write16(0x12, 4);
    CHECK(DSP_Read16(0x12) == 4);
    dma(0x1000, 0x600, 32);
    CHECK(aram[0x600] == 0xA0 && aram[0x400600] == 0xA0);
    RunFor(100);
    // ... up to the last bytes below 4 MiB (0x3FFFE0 lands at 0x7FFFE0 too); from 4 MiB on, not
    aram[0x7FFFE0] = 0;
    aram[0x800000] = 0;
    dma(0x1000, 0x3FFFE0, 32);
    CHECK(aram[0x3FFFE0] == 0xA0 && aram[0x7FFFE0] == 0xA0);
    RunFor(100);
    dma(0x1020, 0x400000, 32);
    CHECK(aram[0x400000] == 0xC0);
    CHECK(aram[0x800000] == 0);
    RunFor(100);
    DSP_Write16(0x12, 0);
    CHECK(DSP_Read16(0x16) & 1);   // AR_MODE reads ready (as old: stored value | 1)
    // a range outside RAM moves nothing, but finishes
    LogClear();
    const uint8_t a700 = aram[0x700];
    dma(MEM1_SIZE, 0x700, 32);
    CHECK(aram[0x700] == a700);
    CHECK(LogContains("outside RAM"));
    RunFor(100);
    CHECK(Ctl() & kAram);
    SetCtl(kAramMask);
    // Wii: no copy, ARINT at once (as old, B-C4b-6)
    g_isGameCube = false;
    dma(0x1000, 0x800, 32);
    CHECK(Ctl() & kAram);
    CHECK(!(Ctl() & kDmaState));
    CHECK(aram[0x800] != 0xA0);
    g_isGameCube = true;
    SetCtl(0);
}

static void TestAudioDma()
{
    std::printf("DSP: audio DMA\n");
    // 10 blocks (320 bytes = 80 frames) at 32 kHz: 80 * 40500000 / 32000 = 101250 ticks
    const uint64_t bufTicks = 101250;
    DSP_SetAISampleRate(32000);
    DSP_Write16(0x30, 0x0000);
    DSP_Write16(0x32, 0x401F);   // (the low 5 bits are dropped)
    CHECK(DSP_Read16(0x32) == 0x4000);
    std::memset(PhysPtr(0x4000), 0x11, 320);
    SetCtl(kAidMask);
    s_pushes.clear();
    s_scheduledAt["AIStream"].clear();
    const uint64_t start = s_now;
    DSP_Write16(0x36, 0x8000 | 10);
    CHECK(DSP_Read16(0x36) == (0x8000 | 10));
    CHECK(DSP_Read16(0x3A) == 9);   // zero-based (Dolphin: remaining - 1)
    // AID 25 ticks after the start
    RunFor(24);
    CHECK(!(Ctl() & kAid));
    RunFor(1);
    CHECK(Ctl() & kAid);
    CHECK(PiCause() & INT_CAUSE_DSP);
    SetCtl(0);   // (AID masked from here: the buffer end doesn't wait for the game)
    // half the buffer: 5 blocks played, 4 left
    RunFor(bufTicks / 2 - 25);
    CHECK(DSP_Read16(0x3A) == 4);
    // the next buffer's address written while this one plays: latched only at its end
    DSP_Write16(0x32, 0x5000);
    RunFor(bufTicks - bufTicks / 2 - 1);
    CHECK(!(Ctl() & kAid));
    RunFor(1);
    CHECK(Ctl() & kAid);   // the reload raises AID
    bool pushed = false;
    for (const Push& p : s_pushes)
        if (p.p == PhysPtr(0x4000) && p.bytes == 320 && p.rate == 32000) pushed = true;
    CHECK(pushed);
    CHECK(DSP_Read16(0x3A) == 9);
    // each deadline from the previous one
    RunFor(bufTicks);
    const std::vector<uint64_t>& at = s_scheduledAt["AIStream"];
    CHECK(at.size() >= 3);
    if (at.size() >= 3)
    {
        CHECK(at[0] == start + bufTicks);
        CHECK(at[1] == start + 2 * bufTicks);
        CHECK(at[2] == start + 3 * bufTicks);
    }
    bool second = false;
    for (const Push& p : s_pushes)
        if (p.p == PhysPtr(0x5000) && p.bytes == 320) second = true;
    CHECK(second);
    // stopped in the middle of a buffer: the blocks played so far go out, nothing is left
    SetCtl(0);
    RunFor(bufTicks / 2);
    s_pushes.clear();
    DSP_Write16(0x36, 10);
    CHECK(!Pending("AIStream"));
    CHECK(DSP_Read16(0x3A) == 0);
    CHECK(!s_pushes.empty() && s_pushes[0].p == PhysPtr(0x5000) && s_pushes[0].bytes == 5 * 32);
    SetCtl(0);
}

// A new length written while a buffer plays (the enable bit kept) is the next buffer's: its
// blocks left, the bytes pushed at its end and its deadline. And a buffer end the scheduler runs
// late (by less than 0.1 s) still puts the next deadline one buffer after the previous one
static void TestAudioDmaReload()
{
    std::printf("DSP: audio DMA length reload, a late buffer end\n");
    const uint64_t bufTicks = 101250;   // 10 blocks at 32 kHz (TestAudioDma)
    DSP_SetAISampleRate(32000);
    SetCtl(0);   // (AID masked: the buffer ends don't wait for the game)
    std::memset(PhysPtr(0x4000), 0x22, 640);
    DSP_Write16(0x30, 0x0000);
    DSP_Write16(0x32, 0x4000);
    s_scheduledAt["AIStream"].clear();
    s_pushes.clear();
    const std::vector<uint64_t>& at = s_scheduledAt["AIStream"];
    const uint64_t start = s_now;
    DSP_Write16(0x36, 0x8000 | 10);
    RunFor(bufTicks / 2);
    DSP_Write16(0x36, 0x8000 | 20);   // the next buffer: 20 blocks
    CHECK(DSP_Read16(0x3A) == 4);     // (this one keeps its 10)
    RunFor(bufTicks - bufTicks / 2);
    CHECK(DSP_Read16(0x3A) == 19);
    CHECK(at.size() >= 2 && at[1] == start + 3 * bufTicks);
    RunFor(2 * bufTicks);
    bool pushed20 = false;
    for (const Push& p : s_pushes)
        if (p.p == PhysPtr(0x4000) && p.bytes == 640) pushed20 = true;
    CHECK(pushed20);
    // late: the first buffer's end runs half a buffer late; the next deadline is two buffers
    // after the start all the same
    DSP_Write16(0x36, 0);
    s_scheduledAt["AIStream"].clear();
    const uint64_t start2 = s_now;
    DSP_Write16(0x36, 0x8000 | 10);
    RunNextLate("AIStream", bufTicks / 2);
    RunFor(bufTicks + bufTicks / 2);
    CHECK(at.size() >= 2 && at[0] == start2 + bufTicks && at[1] == start2 + 2 * bufTicks);
    DSP_Write16(0x36, 0);
    SetCtl(0);
}

// A buffer end that runs more than 0.1 s behind guest time restarts the schedule at now: the
// next deadline is now plus the new buffer's own length, which for an empty buffer is now
// itself (zero ticks), not now plus the 1000 ticks an on-time empty buffer gets (note 4.9)
static void TestAudioDmaCatchUp()
{
    std::printf("DSP: audio DMA after a long stall\n");
    const uint64_t bufTicks = 101250;   // 10 blocks at 32 kHz (TestAudioDma)
    DSP_SetAISampleRate(32000);
    SetCtl(0);   // (AID masked: the buffer ends don't wait for the game)
    DSP_Write16(0x30, 0x0000);
    DSP_Write16(0x32, 0x4000);
    const uint64_t start = s_now;
    DSP_Write16(0x36, 0x8000 | 10);
    DSP_Write16(0x36, 0x8000);   // the next buffer is empty (the DMA kept on)
    s_scheduledAt["AIStream"].clear();
    const uint64_t late = TB_FREQ / 5;   // 0.2 s
    RunNextLate("AIStream", late);
    RunFor(bufTicks + late);
    const std::vector<uint64_t>& at = s_scheduledAt["AIStream"];
    CHECK(!at.empty() && at[0] == start + bufTicks + late);
    // on time again: an empty buffer's next end 1000 ticks on
    CHECK(at.size() >= 2 && at[1] == at[0] + 1000);
    DSP_Write16(0x36, 0);
    SetCtl(0);
}

// ================================================================== AI streaming
static void TestAiStreaming()
{
    std::printf("AI: streaming counter and interrupt\n");
    PI_Write32(0x04, INT_CAUSE_AI);
    // 48 kHz with PSTAT: 10 ms is 480 samples
    AI_Write32(0x00, 1 | 2 | 32);   // PSTAT, 48 kHz, SCRESET
    CHECK(AI_Read32(0x08) == 0);
    CHECK((AI_Read32(0x00) & 32) == 0);   // SCRESET isn't stored
    CHECK(AI_IsPlaying() && AI_StreamRate() == 48000);
    RunFor(TB_FREQ / 100);
    CHECK(AI_Read32(0x08) == 480);
    // 32 kHz: 320 more in the next 10 ms
    AI_Write32(0x00, 1);
    RunFor(TB_FREQ / 100);
    CHECK(AI_Read32(0x08) == 800);
    // stopped: the counter holds
    AI_Write32(0x00, 0);
    RunFor(TB_FREQ / 100);
    CHECK(AI_Read32(0x08) == 800);
    // the interrupt as the counter moves onto AIIT (100 samples at 32 kHz from 0)
    AI_Write32(0x08, 0);
    AI_Write32(0x0C, 100);
    CHECK(AI_Read32(0x0C) == 100);
    AI_Write32(0x00, 1 | 4);   // PSTAT, AIINTMSK
    RunFor(100ull * TB_FREQ / 32000 - 1);
    CHECK(!(AI_Read32(0x00) & 8));
    RunFor(3);
    CHECK(AI_Read32(0x00) & 8);
    CHECK(PiCause() & INT_CAUSE_AI);
    // AIINT written as 1: acknowledged
    AI_Write32(0x00, 1 | 4 | 8);
    CHECK(!(AI_Read32(0x00) & 8));
    CHECK(!(PiCause() & INT_CAUSE_AI));
    // a counter already at AIIT doesn't fire (B-C4b-8)
    AI_Write32(0x08, 100);
    RunFor(TB_FREQ / 1000);
    CHECK(!(AI_Read32(0x00) & 8));
    // the DMA rate bit (AIDFR): 1 = 32 kHz, 0 = 48 kHz, as the audio DMA's zeros show
    AI_Write32(0x00, 0);
    s_pushes.clear();
    RunFor(TB_FREQ / 100);
    CHECK(!s_pushes.empty() && s_pushes.back().rate == 48000);
    AI_Write32(0x00, 64);
    s_pushes.clear();
    RunFor(TB_FREQ / 100);
    CHECK(!s_pushes.empty() && s_pushes.back().rate == 32000);
    AI_Write32(0x04, 0x1234);
    CHECK(AI_Read32(0x04) == 0x1234 && AI_StreamVolume() == 0x1234);
    // SCRESET with the counter running and past 0: back to 0
    AI_Write32(0x00, 1);   // PSTAT, 32 kHz
    RunFor(TB_FREQ / 100);
    CHECK(AI_Read32(0x08) >= 320);
    AI_Write32(0x00, 1 | 32);
    CHECK(AI_Read32(0x08) == 0);
    // AIINTMSK clear: AIINT is set as the counter reaches AIIT, but the PI's AI cause stays low
    AI_Write32(0x00, 1 | 8);   // (PSTAT, no mask, any AIINT acknowledged)
    AI_Write32(0x08, 0);
    AI_Write32(0x0C, 100);
    RunFor(100ull * TB_FREQ / 32000 + 2);
    CHECK(AI_Read32(0x00) & 8);
    CHECK(!(PiCause() & INT_CAUSE_AI));
    AI_Write32(0x00, 8);   // (stopped, acknowledged)
}

// ================================================================== VI
// The GameCube timebase gives whole numbers: 3 ticks a sample at 13.5 MHz, 1287 ticks a
// half-line at HLW 429.
static void VIWrite32(uint32_t off, uint32_t v)
{
    VI_Write16(off, (uint16_t)(v >> 16));
    VI_Write16(off + 2, (uint16_t)v);
}
// the field rate LogTiming reported
static bool LoggedRate(const char* rate) { return LogContains(std::string(rate) + " fields a second"); }

// right after HW_Init: Dolphin's preset, with the as-old clock select
static void TestViInit()
{
    std::printf("VI: the preset\n");
    CHECK(LoggedRate("59.94"));   // 1050 half-lines at HLW 429, 27 MHz (B-C4b-12)
    CHECK(VI_Read16(0x6E) == 1);  // component cable (no DF_NO_PROGRESSIVE), NTSC-J 0
    CHECK(VI_Read16(0x6C) == 0);
    CHECK(VI_Read16(0x00) == 6 && VI_Read16(0x02) == 0x0101);
    CHECK(VI_Read16(0x06) == 429 && VI_Read16(0x48) == 0x2828);
    CHECK(VI_Read16(0x30) == 0x1107 && VI_Read16(0x32) == 430);   // DI0: enabled, VCT 263, HCT 430
    CHECK(VI_Read16(0x34) == 0x1001 && VI_Read16(0x36) == 1);     // DI1: enabled, VCT 1, HCT 1
    CHECK(VI_Read16(0x0E) == 502 && VI_Read16(0x0C) == 5 && VI_Read16(0x12) == 503 && VI_Read16(0x10) == 4);
}

static void TestVi()
{
    std::printf("VI: timing, beam and display interrupts\n");
    // no display interrupts but the test's own from here
    for (uint32_t o = 0x30; o < 0x40; o += 2) VI_Write16(o, 0);
    // NTSC: EQU 6, ACV 240; odd PRB 24 PSB 3, even PRB 25 PSB 2 -> 525 + 525 half-lines
    LogClear();
    VI_Write16(0x00, (240 << 4) | 6);
    VIWrite32(0x0C, (3u << 16) | 24);
    VIWrite32(0x10, (2u << 16) | 25);
    VI_Write16(0x06, 429);
    CHECK(LogContains("1050 half-lines"));
    CHECK(LoggedRate("59.94"));
    uint32_t f0 = g_viFieldCount;
    RunFor(TB_FREQ + 10);
    CHECK(g_viFieldCount - f0 == 59);   // 59.94 a second: 59 field starts in the second after
    // beam positions from guest time: restart, then the middle of half-lines 10 and 11
    VI_Write16(0x06, 429);
    CHECK(VI_Read16(0x2C) == 1 && VI_Read16(0x2E) == 1);
    RunFor(10 * 1287 + 643);
    CHECK(VI_Read16(0x2C) == 6);                 // 1 + 10 / 2
    CHECK(VI_Read16(0x2E) == 215);               // 1 + (0 + 643/1287) * 429
    RunFor(1287);
    CHECK(VI_Read16(0x2C) == 6);                 // 1 + 11 / 2
    CHECK(VI_Read16(0x2E) == 644);               // 1 + (1 + 643/1287) * 429
    VI_Write16(0x2C, 5);                         // beam writes are ignored
    CHECK(VI_Read16(0x2C) == 6);
    // display interrupts: DI2 at VCT 100, HCT 1 (half-line 198), enabled; DI3 the same place,
    // not enabled: its status bit is set here because DI2's event runs on the same half-line,
    // and the interrupt line follows DI2 only
    VI_Write16(0x06, 429);   // (restart at half-line 0)
    VIWrite32(0x38, (1u << 28) | (100u << 16) | 1);
    VIWrite32(0x3C, (100u << 16) | 1);
    PI_Write32(0x04, INT_CAUSE_VI);
    RunFor(198 * 1287);
    CHECK(!(VI_Read16(0x38) & 0x8000));
    CHECK(!(PiCause() & INT_CAUSE_VI));
    RunFor(2);
    CHECK(VI_Read16(0x38) & 0x8000);
    CHECK(VI_Read16(0x3C) & 0x8000);
    CHECK(PiCause() & INT_CAUSE_VI);
    // acknowledged: the line drops although DI3's status stays (not enabled)
    VI_Write16(0x38, (uint16_t)((1u << 12) | 100));
    CHECK(!(PiCause() & INT_CAUSE_VI));
    CHECK(VI_Read16(0x3C) & 0x8000);
    // HCT past the half-line width: the second half of the line (half-line 199)
    VI_Write16(0x06, 429);
    VIWrite32(0x3C, 0);
    VIWrite32(0x38, (1u << 28) | (100u << 16) | 500);
    RunFor(198 * 1287 + 2);
    CHECK(!(VI_Read16(0x38) & 0x8000));
    RunFor(1287);
    CHECK(VI_Read16(0x38) & 0x8000);
    // HCT equal to the half-line width: still the line's first half (half-line 198); only an
    // HCT past it is the second half
    VI_Write16(0x06, 429);
    VIWrite32(0x38, (1u << 28) | (100u << 16) | 429);
    RunFor(198 * 1287);
    CHECK(!(VI_Read16(0x38) & 0x8000));
    RunFor(2);
    CHECK(VI_Read16(0x38) & 0x8000);
    // VCT 0 never matches
    VIWrite32(0x38, (1u << 28) | 0);
    RunFor(1050 * 1287);
    CHECK(!(VI_Read16(0x38) & 0x8000));
    // the reset bit clears all four interrupt registers and isn't stored
    VIWrite32(0x38, (1u << 28) | (100u << 16) | 1);
    VI_Write16(0x02, 0x0103);
    CHECK(VI_Read16(0x38) == 0 && VI_Read16(0x3A) == 0 && VI_Read16(0x3C) == 0 && VI_Read16(0x3E) == 0);
    CHECK(VI_Read16(0x02) == 0x0101);
    // POFF: the address shifted left by 5; a write with CLRPOFF bits clears it
    VI_Write16(0x1C, 0x1000);
    VI_Write16(0x1E, 0x0100);
    CHECK(VI_GetXFBAddrTop() == 0x2000);
    VI_Write16(0x1C, 0x9000);
    CHECK(!(VI_Read16(0x1C) & 0x1000));
    CHECK(VI_GetXFBAddrTop() == 0x0100);
    // the bottom field's address follows the top's POFF, whatever its own bit says (Brawl sets
    // it in the top one only)
    VIWrite32(0x1C, 0x10800040);
    VIWrite32(0x24, 0x00804B40);
    CHECK(VI_GetXFBAddrTop() == 0x10000800);
    CHECK(VI_GetXFBAddrBottom() == 0x10096800);
    VIWrite32(0x1C, 0x00002000);
    VIWrite32(0x24, 0x10003000);
    CHECK(VI_GetXFBAddrTop() == 0x2000);
    CHECK(VI_GetXFBAddrBottom() == 0x3000);
    // each CLRPOFF bit alone clears it: bit 13, then bit 14 (written with POFF itself set)
    VI_Write16(0x1C, 0x3000);
    CHECK(!(VI_Read16(0x1C) & 0x1000));
    VI_Write16(0x1C, 0x5000);
    CHECK(!(VI_Read16(0x1C) & 0x1000));
    VI_Write16(0x24, 0x3000);   // (and the bottom field's)
    CHECK(!(VI_Read16(0x24) & 0x1000));
    VI_Write16(0x1C, 0);
    VI_Write16(0x24, 0);
    // PAL: HLW 432, EQU 5, ACV 287; odd PRB 35 PSB 1, even PRB 36 PSB 0 -> 625 + 625: 50 a second
    LogClear();
    VI_Write16(0x00, (287 << 4) | 5);
    VIWrite32(0x0C, (1u << 16) | 35);
    VIWrite32(0x10, (0u << 16) | 36);
    VI_Write16(0x06, 432);
    CHECK(LogContains("1250 half-lines"));
    CHECK(LoggedRate("50.00"));
    f0 = g_viFieldCount;
    RunFor(TB_FREQ + 10);
    CHECK(g_viFieldCount - f0 == 50);
    // 480p: 54 MHz clock, EQU 6, ACV 480, both fields PRB 70 PSB 2 -> 2100 half-lines at HLW 429
    LogClear();
    VI_Write16(0x00, (480 << 4) | 6);
    VIWrite32(0x0C, (2u << 16) | 70);
    VIWrite32(0x10, (2u << 16) | 70);
    VI_Write16(0x06, 429);
    VI_Write16(0x6C, 1);
    CHECK(LogContains("2100 half-lines"));
    CHECK(LogContains("54 MHz"));
    CHECK(LoggedRate("59.94"));
    f0 = g_viFieldCount;
    RunFor(TB_FREQ + 10);
    CHECK(g_viFieldCount - f0 == 59);
    VI_Write16(0x6C, 0);
    // An odd half-line total: odd field EQU 6, PRB 24, ACV 240, PSB 3 = 525 half-lines, even field
    // PRB 25, PSB 1 = 524: 1049 a frame. The even field starts after the odd field's 525 half-lines
    // (Dolphin's Update), not at half the frame (524)
    VI_Write16(0x00, (240 << 4) | 6);
    VIWrite32(0x0C, (3u << 16) | 24);
    VIWrite32(0x10, (1u << 16) | 25);
    VI_Write16(0x06, 429);   // (restart at half-line 0)
    f0 = g_viFieldCount;
    RunFor(524 * 1287 + 2);
    CHECK(g_viFieldCount == f0);
    RunFor(1287);
    CHECK(g_viFieldCount - f0 == 1);
    RunFor(524 * 1287);
    CHECK(g_viFieldCount - f0 == 2);   // (the next frame's odd field at 1049)
    // the horizontal beam's half-line parity counts within the frame: half-line 1049 is the next
    // frame's 0, a line's first half (Dolphin's count restarts at 0 with the frame)
    VI_Write16(0x06, 429);
    RunFor(1049 * 1287 + 643);
    CHECK(VI_Read16(0x2C) == 1);
    CHECK(VI_Read16(0x2E) == 215);   // 1 + (0 + 643/1287) * 429
    // back to NTSC
    VIWrite32(0x10, (2u << 16) | 25);
    VI_Write16(0x06, 429);
    // which XFB each field shows: the odd one (the frame's start) the top address, the even one
    // the bottom's. 640 x 240, a line of 1280 bytes: STD and WPL 40, in 32 bytes and 16 pixels
    VIWrite32(0x1C, 0x10800040);
    VIWrite32(0x24, 0x00804B40);
    VI_Write16(0x48, (40 << 8) | 40);
    VI_Write16(0x06, 429);   // (restart at half-line 0)
    s_shownFields.clear();
    s_showAtVI = true;
    RunFor(1050 * 1287 + 2);
    const std::vector<ShownField> apart = { { 0x10096800, 640, 1280, 240, 480 }, { 0x10000800, 640, 1280, 240, 480 } };
    CHECK(s_shownFields == apart);
    // both fields in one XFB, the bottom's lines one further down (STD twice WPL): each field
    // shows the whole picture from its first line
    VIWrite32(0x24, 0x00800068);   // 10000800 + 1280
    VI_Write16(0x48, (40 << 8) | 80);
    VI_Write16(0x06, 429);
    s_shownFields.clear();
    RunFor(1050 * 1287 + 2);
    const std::vector<ShownField> together(2, ShownField{ 0x10000800, 640, 1280, 480, 480 });
    CHECK(s_shownFields == together);
    s_showAtVI = false;
    VI_Write16(0x48, 0);
    VIWrite32(0x1C, 0x00002000);   // (CLRPOFF: the flag off again)
    VIWrite32(0x1C, 0);
    VIWrite32(0x24, 0);
}

// ================================================================== EXI
// an immediate transfer on channel 0: n bytes of DATA, read (type 0) or write (type 1)
static uint32_t ExiImm(uint32_t data, uint32_t n, uint32_t type)
{
    EXI_Write32(0x10, data);
    EXI_Write32(0x0C, 1 | (type << 2) | ((n - 1) << 4));
    return EXI_Read32(0x10);
}
// selects the IPL device (channel 0, chip select 2) afresh and sends it a command
static void IplCommand(uint32_t cmd)
{
    EXI_Write32(0x00, 0);         // deselect
    EXI_Write32(0x00, 2u << 7);   // select device 1
    ExiImm(cmd, 4, 1);
}
static uint32_t IplAddr(uint32_t addr, bool write) { return (write ? 0x80000000u : 0u) | (addr << 6); }
// days from 1970-01-01 to a date of the (proleptic) Gregorian calendar: the RTC check's own
// reckoning, independent of the C library's time conversions
static int64_t DaysFromCivil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;   // (the year counted from March, so the leap day comes last)
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);                          // year of the era
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;    // day of the year
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;              // day of the era
    return era * 146097 + (int64_t)doe - 719468;
}

// ---- the memory card when the program ends right after a save (hw/exi.cpp EXI_FinishCardSaves)
// One 512-byte page of the card written as the game's library does: selected, the command with
// the address, the page by DMA, deselected
static uint32_t s_testSlot = 0;   // 0 slot A, 1 slot B: an EXI channel each
static void CardPage(uint32_t at, const uint8_t* bytes)
{
    const uint32_t ch = 0x14 * s_testSlot;
    const auto send = [&](uint32_t data, uint32_t n) {
        EXI_Write32(ch + 0x10, data);
        EXI_Write32(ch + 0x0C, 1 | (1 << 2) | ((n - 1) << 4));
    };
    EXI_Write32(ch, 0);
    EXI_Write32(ch, 1u << 7);
    send(0xF2000000u | (at >> 17 & 0xFF) << 16 | (at >> 9 & 0xFF) << 8 | (at >> 7 & 3), 4);
    send(0, 1);   // (the address' last 7 bits)
    std::memcpy(PhysPtr(0x7000), bytes, 512);
    EXI_Write32(ch + 0x04, 0x7000);
    EXI_Write32(ch + 0x08, 512);
    EXI_Write32(ch + 0x0C, 1 | (1 << 2) | 2);
    EXI_Write32(ch, 0);
}
constexpr uint32_t kTestCard = 0x200000;   // 16 Mbit
static gci::File TestSave(uint8_t fill)
{
    gci::File f;
    std::memcpy(f.entry.data(), "ZHBE01", 6);
    std::memcpy(f.entry.data() + 8, "stop", 4);
    f.entry[0x39] = 2;   // two blocks
    f.data.assign(2 * gci::kBlockSize, fill);
    return f;
}
static std::vector<uint8_t> TestCard(uint8_t fill)
{
    std::vector<uint8_t> card(kTestCard, 0xFF);
    const uint8_t flash[12] = {};
    gci::FormatCard(card.data(), kTestCard, 16, flash);
    std::vector<std::string> notes;
    gci::WriteCard(card.data(), kTestCard, { TestSave(fill) }, notes);
    return card;
}
// the fill bytes of the save's two blocks in the .gci file as it is on the disk ("" none, "??" not a whole one)
static std::string OnDisk()
{
    std::error_code ec;
    for (const auto& e : std::filesystem::recursive_directory_iterator(IOS_NandRoot(), ec))
    {
        if (e.path().extension() != ".gci" || e.path().parent_path().filename() != (s_testSlot ? "Card B" : "Card A")) continue;
        const std::string b = ReadHostFile(e.path());
        if (b.size() != gci::kEntrySize + 2 * gci::kBlockSize) return "??";
        return { b[gci::kEntrySize], b[gci::kEntrySize + gci::kBlockSize] };
    }
    return "";
}
// The game's thread for as long as `stop` runs on this one: it holds while a pause does, as
// Cpu_PauseIfRequested, else 1 ms passes at a time (of the console's, at the game's speed) and the
// poll hook runs. `work`
// is what the game itself does at the start of each of these, `look` comes at the end.
static bool StopWhileGameRuns(uint32_t limitMs, const std::function<void(int)>& work = {}, const std::function<void(int)>& look = {})
{
    std::atomic<bool> over{ false };
    std::thread game([&] {
        for (int i = 0; !over; )
        {
            if (!Pause_Holds())
            {
                if (work) work(i);
                s_now += TB_FREQ / 1000 * s_speed / 100;
                s_pollHook();
                if (look) look(i);
                i++;
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    });
    const bool written = EXI_FinishCardSaves(limitMs);
    over = true;
    game.join();
    return written;
}
static void TestCardStop()
{
    std::printf("EXI: the memory card's last save when the program ends\n");
    constexpr uint32_t kLong = 30'000;   // (a limit a busy computer doesn't reach either)
    g_config.gcSlotA = g_config.gcSlotB = 1;
    // a card file from before saves were .gci files, whose save can't be written at first
    // (platform/save_file.h: as on a full disk): the file keeps its name, since it is the only place
    // that save is in, and the next start would read it again
    const std::filesystem::path raw = std::filesystem::path(IOS_NandRoot()) / "memcard" / "ZHBE01_A.raw", moved = raw.string() + ".converted";
    std::filesystem::create_directories(raw.parent_path());
    const std::vector<uint8_t> before = TestCard('r');
    std::ofstream(raw, std::ios::binary).write((const char*)before.data(), (std::streamsize)before.size());
    const auto kept = [&] { return std::filesystem::exists(raw) && !std::filesystem::exists(moved) && OnDisk() == ""; };
    g_saveFileFailClose = [](const std::filesystem::path&) { return true; };
    EXI_Write32(0x00, 1u << 7);   // (the cards are opened by their first use)
    EXI_Write32(0x00, 0);
    CHECK(s_pollHook != nullptr);
    if (!s_pollHook) return;
    CHECK(kept());
    CHECK(!StopWhileGameRuns(kLong));   // (tried again, and still not possible)
    CHECK(kept());
    g_saveFileFailClose = nullptr;
    // now the save is written, but another program has the card file open, so it keeps its name for now: noted beside it (old_card.h),
    // and tried again after 5 of the console's seconds, then after 10
    const std::filesystem::path noted = raw.string() + ".moved";
    static int renames;
    renames = 0;
    g_saveFileFailRename = [](const std::filesystem::path&, const std::filesystem::path& to) {
        const bool ours = to.extension() == ".converted";
        renames += ours;
        return ours;
    };
    CHECK(StopWhileGameRuns(kLong));
    CHECK(OnDisk() == "rr" && std::filesystem::exists(raw) && !std::filesystem::exists(moved) && std::filesystem::exists(noted) && renames == 1);
    const auto pass = [](uint32_t seconds) {
        s_now += (uint64_t)TB_FREQ * seconds;
        s_pollHook();
    };
    pass(3);
    CHECK(renames == 1);
    pass(3);
    CHECK(renames == 2);
    g_saveFileFailRename = nullptr;
    pass(6);
    CHECK(std::filesystem::exists(raw));
    pass(5);
    CHECK(OnDisk() == "rr" && !std::filesystem::exists(raw) && std::filesystem::exists(moved) && !std::filesystem::exists(noted));
    g_pauseLifted = false;
    const auto write = [](const std::vector<uint8_t>& card, uint32_t from, uint32_t to) {
        for (uint32_t at = from; at < to; at += 512) CardPage(at, card.data() + at);
    };
    constexpr uint32_t kTables = 5 * gci::kBlockSize, kFirst = kTables + gci::kBlockSize, kEnd = kFirst + gci::kBlockSize;

    // nothing written: no waiting (nobody runs the game here), and a pause stays one
    g_pauseRequested = true;
    CHECK(EXI_FinishCardSaves(kLong));
    CHECK(Pause_Holds());
    g_pauseRequested = false;

    // a save, then Stop at once
    write(TestCard('a'), 0, kEnd);
    CHECK(OnDisk() == "rr");
    CHECK(StopWhileGameRuns(kLong));
    CHECK(OnDisk() == "aa");

    // a save, a pause within the half second, then Stop
    write(TestCard('b'), 0, kEnd);
    g_pauseLifted = false;
    g_pauseRequested = true;
    CHECK(StopWhileGameRuns(kLong));
    CHECK(OnDisk() == "bb");

    // the clock stands still between a write and the look at it, on an even and on an odd tick: half a save isn't written out
    write(TestCard('x'), 0, kFirst);
    s_now &= ~1ull;
    for (int i = 0; i < 2; i++, s_now++)
    {
        write(TestCard('x'), 0, kFirst);
        s_pollHook();
        CHECK(OnDisk() == "bb");
    }

    // Stop (and a pause) in the middle of a save, whose tables and first block are on the card:
    // the game writes the rest, and only the whole save goes to the disk
    write(TestCard('c'), 0, kFirst);
    g_pauseLifted = false;
    std::string between;
    const std::vector<uint8_t> c = TestCard('c');
    CHECK(StopWhileGameRuns(kLong, [&](int i) {
        if (i == 400) between = OnDisk();
        if (i == 400) write(c, kFirst, kEnd);
    }));
    CHECK(between == "bb");
    CHECK(OnDisk() == "cc");
    g_pauseRequested = false;

    // a game that never gets done: given up at the limit, and the file is the last whole save
    const std::vector<uint8_t> d = TestCard('d');
    write(d, 0, kFirst);
    CHECK(!StopWhileGameRuns(300, [&](int) { CardPage(kTables, d.data() + kTables); }));
    CHECK(OnDisk() == "cc");
    write(d, kFirst, kEnd);
    CHECK(StopWhileGameRuns(kLong));
    CHECK(OnDisk() == "dd");

    // a save that couldn't be written (platform/save_file.h: as on a full disk) is tried once more:
    // still not possible, then possible (long before the next try that would come by itself, 5 s or more)
    g_saveFileFailClose = [](const std::filesystem::path&) { return true; };
    write(TestCard('e'), 0, kEnd);
    CHECK(!StopWhileGameRuns(kLong));
    CHECK(OnDisk() == "dd");
    CHECK(!StopWhileGameRuns(kLong));
    g_saveFileFailClose = nullptr;
    int whole = -1;
    CHECK(StopWhileGameRuns(kLong, {}, [&](int i) {
        if (whole < 0 && OnDisk() == "ee") whole = i;
    }));
    CHECK(whole >= 0 && whole < 1000);

    write(TestCard('e'), 0, kEnd);
    CHECK(StopWhileGameRuns(kLong));
    // a clock that is far back: the half second begins anew, nothing half is written and nothing is held
    s_now += 7200ull * TB_FREQ;
    write(TestCard('t'), 0, kFirst);
    s_now -= 3600ull * TB_FREQ;
    s_pollHook();
    CHECK(OnDisk() == "ee");
    write(TestCard('t'), kFirst, kEnd);
    s_now -= 3000ull * TB_FREQ;
    s_pollHook();
    CHECK(OnDisk() == "ee");
    s_now += TB_FREQ;   // (while the game goes on, not only at Stop)
    s_pollHook();
    CHECK(OnDisk() == "tt");

    // a slowed-down game: the half second is the console's, so it would take 2 and 5 real ones
    g_pauseLifted = false;
    char fill = 'f';
    for (const uint32_t speed : { 25u, 10u })
    {
        const std::string want(2, fill);
        write(TestCard((uint8_t)fill++), 0, kEnd);
        s_speed = speed;
        whole = -1;
        CHECK(StopWhileGameRuns(kLong, {}, [&](int i) {
            if (whole < 0 && OnDisk() == want) whole = i;
        }));
        CHECK(whole >= 0 && whole < 1000);
    }
    // a faster one stays as it is, and with nothing to write so does a slow one
    write(TestCard('h'), 0, kEnd);
    s_speed = 200;
    CHECK(StopWhileGameRuns(kLong));
    CHECK(OnDisk() == "hh" && s_speed == 200);
    s_speed = 25;
    CHECK(EXI_FinishCardSaves(kLong));
    CHECK(s_speed == 25);
    s_speed = 100;

    // the card in slot B
    s_testSlot = 1;
    write(TestCard('i'), 0, kEnd);
    CHECK(OnDisk() == "");
    CHECK(StopWhileGameRuns(kLong));
    CHECK(OnDisk() == "ii");
    s_testSlot = 0;
    CHECK(OnDisk() == "hh");

    // both cards at the same moment, and the program is asked to end while the first one is written: the second one is written too
    write(TestCard('j'), 0, kEnd);
    s_testSlot = 1;
    write(TestCard('k'), 0, kEnd);
    static std::unique_ptr<EndAsked> s_end;
    static int s_heldUp = -1;
    g_saveFileFailRename = [](const std::filesystem::path&, const std::filesystem::path& to) {
        if (!s_end) s_end = std::make_unique<EndAsked>();
        else if (to.parent_path().filename() == "Card B") s_heldUp = s_end->HeldUp();   // (and the test's game goes on)
        return false;
    };
    CHECK(StopWhileGameRuns(kLong));
    g_saveFileFailRename = nullptr;
    s_end.reset();
    CHECK(s_heldUp == 0);
    CHECK(OnDisk() == "kk");
    s_testSlot = 0;
    CHECK(OnDisk() == "jj");

    g_pauseLifted = false;
    g_config.gcSlotA = g_config.gcSlotB = 0;
}

static void TestExi()
{
    std::printf("EXI: the IPL device and the channels\n");
    // SRAM: Dolphin's template (checksums 0x002C/0xFFD0, flags 0x2C, the slots' flash IDs)
    IplCommand(IplAddr(0x800004, false));
    CHECK(ExiImm(0, 4, 0) == 0x002CFFD0);
    IplCommand(IplAddr(0x800014, false));
    CHECK((ExiImm(0, 4, 0) & 0xFF) == 0x2C);
    CHECK(ExiImm(0, 4, 0) == 0x444F4C50);   // "DOLP" at 0x18
    IplCommand(IplAddr(0x80003C, false));
    CHECK((ExiImm(0, 4, 0) & 0xFFFF) == 0x6E6D);
    // the RTC: SRAM 0-3 is EXI_RtcSeconds() as of the command; reading past 0x43 wraps to 0
    IplCommand(IplAddr(0x800040, false));
    const uint32_t rtc = EXI_RtcSeconds();
    (void)ExiImm(0, 4, 0);
    const uint32_t wrapped = ExiImm(0, 4, 0);
    CHECK(wrapped + 2 >= rtc && wrapped <= rtc + 2);
    // SRAM write and read back
    IplCommand(IplAddr(0x800020, true));
    ExiImm(0xAABBCCDD, 4, 1);
    IplCommand(IplAddr(0x800020, false));
    CHECK(ExiImm(0, 4, 0) == 0xAABBCCDD);
    // the chip select starts a new command: two command bytes, reselect, a whole command works
    EXI_Write32(0x00, 0);
    EXI_Write32(0x00, 2u << 7);
    ExiImm(0x2000, 2, 1);
    IplCommand(IplAddr(0x800020, false));
    CHECK(ExiImm(0, 4, 0) == 0xAABBCCDD);
    // the UART: a line ends on CR or LF (as old), NUL is dropped, reads give 0
    LogClear();
    IplCommand(IplAddr(0x800400, true));
    ExiImm(('H' << 24) | ('i' << 16) | ('\n' << 8) | 0, 4, 1);
    CHECK(LogContains("[UART] Hi"));   // (the tag and form a test script parses)
    LogClear();
    IplCommand(IplAddr(0x800400, true));
    ExiImm(('O' << 24) | ('K' << 16) | ('\r' << 8) | 0, 4, 1);
    CHECK(LogContains("[UART] OK"));
    IplCommand(IplAddr(0x800400, false));
    CHECK(ExiImm(0xFFFFFFFF, 1, 0) == 0);   // (the bytes not transferred read 0, as Dolphin's)
    // the Wii RTC flags byte at 0x840020
    IplCommand(IplAddr(0x840020, true));
    ExiImm(0x5A000000, 1, 1);
    IplCommand(IplAddr(0x840020, false));
    CHECK((ExiImm(0, 1, 0) >> 24) == 0x5A);
    // the boot ROM's Western font at 0x1FCF00: Yay0-compressed
    IplCommand(IplAddr(0x1FCF00, false));
    CHECK(ExiImm(0, 4, 0) == 0x59617930);   // "Yay0"
    // TCINT on completion, raised with its mask, write 1 to clear
    PI_Write32(0x04, INT_CAUSE_EXI);
    EXI_Write32(0x00, (2u << 7) | 4);   // TCINT mask
    ExiImm(0, 1, 0);
    CHECK(EXI_Read32(0x00) & 8);
    CHECK(PiCause() & INT_CAUSE_EXI);
    CHECK(!(EXI_Read32(0x0C) & 1));     // TSTART done
    EXI_Write32(0x00, (2u << 7) | 4);   // a 0 there leaves it set
    CHECK(EXI_Read32(0x00) & 8);
    EXI_Write32(0x00, (2u << 7) | 4 | 8);
    CHECK(!(EXI_Read32(0x00) & 8));
    CHECK(!(PiCause() & INT_CAUSE_EXI));
    // EXT: nothing in the slots
    CHECK(!(EXI_Read32(0x00) & 0x1000));
    CHECK(!(EXI_Read32(0x14) & 0x1000));
    // the registers' masks (as old: MAR keeps MEM2 addresses)
    EXI_Write32(0x04, 0xFFFFFFFF);
    EXI_Write32(0x08, 0xFFFFFFFF);
    CHECK(EXI_Read32(0x04) == 0x1FFFFFE0 && EXI_Read32(0x08) == 0x03FFFFE0);
    // a DMA outside RAM completes without moving anything (B-C4b-15)
    LogClear();
    EXI_Write32(0x04, MEM1_SIZE);
    EXI_Write32(0x08, 32);
    EXI_Write32(0x0C, 1 | 2);
    CHECK(EXI_Read32(0x00) & 8);
    CHECK(LogContains("outside RAM"));
    // a DMA read from the IPL into RAM: the font's first bytes
    IplCommand(IplAddr(0x1FCF00, false));
    EXI_Write32(0x04, 0x6000);
    EXI_Write32(0x08, 32);
    EXI_Write32(0x0C, 1 | 2);
    CHECK(Read32(0x80006000) == 0x59617930);
    // the third channel's registers, and nothing beyond
    EXI_Write32(0x28 + 0x10, 0x12345678);
    CHECK(EXI_Read32(0x28 + 0x10) == 0x12345678);
    CHECK(EXI_Read32(0x3C) == 0);
    EXI_Write32(0x00, 0);

    // the RTC counts from the 2000 epoch; the expected value is worked out here from local time alone
    {
        const time_t now = time(nullptr);
        struct tm lt = {};
#ifdef _WIN32
        localtime_s(&lt, &now);
#else
        localtime_r(&now, &lt);
#endif
        const int64_t days = DaysFromCivil(lt.tm_year + 1900, (unsigned)lt.tm_mon + 1, (unsigned)lt.tm_mday) - DaysFromCivil(2000, 1, 1);
        const int64_t expect = days * 86400 + lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec;
        const int64_t diff = (int64_t)EXI_RtcSeconds() - expect;
        CHECK(diff >= -2 && diff <= 2);
    }
    // EXTINT (0x800) is write 1 to clear: a 1 written there doesn't set it (its mask, 0x400, is
    // stored). (Nothing in this build raises EXTINT, so "a 0 written keeps it" can't be shown.)
    PI_Write32(0x04, INT_CAUSE_EXI);
    EXI_Write32(0x00, 0x800 | 0x400);
    CHECK(!(EXI_Read32(0x00) & 0x800));
    CHECK(EXI_Read32(0x00) & 0x400);
    CHECK(!(PiCause() & INT_CAUSE_EXI));
    // EXT (bit 12): 1 with a device in the slot whatever was written, 0 with none
    g_config.gcSlotA = 2;   // (a microphone in slot A)
    EXI_Write32(0x00, 0);
    CHECK(EXI_Read32(0x00) & 0x1000);
    g_config.gcSlotA = 0;
    EXI_Write32(0x00, 0x1000);
    CHECK(!(EXI_Read32(0x00) & 0x1000));
    // after an immediate write, DATA still holds what was written (not the device's answers):
    // no device selected (answers 0xFF), and the IPL device's command bytes (answered 0xFF)
    EXI_Write32(0x00, 0);
    CHECK(ExiImm(0x11223344, 4, 1) == 0x11223344);
    IplCommand(IplAddr(0x800020, false));
    CHECK(EXI_Read32(0x10) == IplAddr(0x800020, false));
    EXI_Write32(0x00, 0);
}

// ================================================================== Hollywood
static void TestHollywood()
{
    std::printf("Hollywood: IPC and interrupts\n");
    PI_Write32(0x04, INT_CAUSE_WII_IPC);
    CHECK(HLW_Read32(0x34) == 0x40000000);   // IPC_Init: the Broadway bit enabled
    // the PPC message trace switch is read at the first PPC message write, not at load time
    // (Android sets RECOMP_* variables after the library loads): set long after start-up, it
    // still turns the trace on
#ifdef _WIN32
    _putenv_s("RECOMP_IOS_TRACE", "1");
#else
    setenv("RECOMP_IOS_TRACE", "1", 1);
#endif
    LogClear();
    // the control register's PPC view: X1 bit 0, X2 bit 3, IY1 bit 4, IY2 bit 5
    HLW_Write32(0x00, 0x00ABC000);
    CHECK(LogContains("PPC message 00abc000"));
    s_iosRequests.clear();
    HLW_Write32(0x04, 0x39);
    CHECK(HLW_Read32(0x04) == 0x39);
    CHECK(s_iosRequests.size() == 1 && s_iosRequests[0] == 0x00ABC000);   // X1: the request
    IPC_ClearX1();
    CHECK(HLW_Read32(0x04) == 0x38);
    CHECK(HLW_Read32(0x00) == 0x00ABC000);
    // a reply: Y1, the interrupt 100 ticks later
    IPC_GenerateReply(0x00DEF000);
    CHECK(HLW_Read32(0x08) == 0x00DEF000);
    CHECK(HLW_Read32(0x04) & 4);
    CHECK(!IPC_IsReady());
    RunFor(99);
    CHECK(!(PiCause() & INT_CAUSE_WII_IPC));
    RunFor(1);
    CHECK(PiCause() & INT_CAUSE_WII_IPC);
    CHECK(HLW_Read32(0x30) & 0x40000000);
    // the PI can't clear the IPC cause (B-C4b-17)
    PI_Write32(0x00, 0xFFFFFFFF);
    CHECK(PiCause() & INT_CAUSE_WII_IPC);
    // Y1 acknowledged (written as 1 with IY1 set): Y1 clears, the Broadway flag is set
    HLW_Write32(0x04, 0x30 | 4);
    CHECK(!(HLW_Read32(0x04) & 4));
    CHECK(HLW_Read32(0x30) & 0x40000000);
    CHECK(!IPC_IsReady());
    HLW_Write32(0x30, 0x40000000);
    CHECK(!(PiCause() & INT_CAUSE_WII_IPC));
    CHECK(IPC_IsReady());
    // an ack: Y2, the interrupt 100 ticks later
    IPC_GenerateAck();
    CHECK(HLW_Read32(0x04) & 2);
    RunFor(99);
    CHECK(!(PiCause() & INT_CAUSE_WII_IPC));
    RunFor(1);
    CHECK(PiCause() & INT_CAUSE_WII_IPC);
    HLW_Write32(0x04, 0x30 | 2);
    HLW_Write32(0x30, 0x40000000);
    CHECK(IPC_IsReady());
    // with IY1 set and Y1 clear, a 1 written to Y1 raises the Broadway flag (PPC flag bit 30)
    // and, unmasked, the IPC cause (Dolphin: the write sets the flag even as it clears Y1)
    HLW_Write32(0x04, 0x10);
    HLW_Write32(0x30, 0xFFFFFFFF);
    CHECK(HLW_Read32(0x30) == 0 && !(PiCause() & INT_CAUSE_WII_IPC));
    HLW_Write32(0x04, 0x10 | 4);
    CHECK(HLW_Read32(0x30) & 0x40000000);
    CHECK(PiCause() & INT_CAUSE_WII_IPC);
    HLW_Write32(0x30, 0x40000000);
    // the same for IY2 and Y2
    HLW_Write32(0x04, 0x20);
    CHECK(!(PiCause() & INT_CAUSE_WII_IPC));
    HLW_Write32(0x04, 0x20 | 2);
    CHECK(HLW_Read32(0x30) & 0x40000000);
    CHECK(PiCause() & INT_CAUSE_WII_IPC);
    HLW_Write32(0x30, 0x40000000);
    // with IY1 clear, writing Y1 raises nothing
    HLW_Write32(0x04, 0);
    HLW_Write32(0x04, 4);
    CHECK(!(HLW_Read32(0x30) & 0x40000000));
    CHECK(!(PiCause() & INT_CAUSE_WII_IPC));
    // GPIO: inputs show the disc (bit 7), never bit 15; out and direction stored
    CHECK(HLW_Read32(0xC8) == 0x80);
    HLW_Write32(0xC0, 0x1234);
    HLW_Write32(0xC4, 0x5678);
    CHECK(HLW_Read32(0xE0) == 0x1234 && HLW_Read32(0xE4) == 0x5678);
    // a mask write with the Broadway bit resets the IPC side only (as old, B-C4b-16)
    HLW_Write32(0x00, 0x1111);
    HLW_Write32(0x04, 0x30);
    HLW_Write32(0x34, 0x40000000);
    CHECK(HLW_Read32(0x04) == 0 && HLW_Read32(0x00) == 0 && HLW_Read32(0x30) == 0);
    CHECK(HLW_Read32(0x34) == 0x40000000);
    CHECK(HLW_Read32(0xC0) == 0x1234);
    CHECK(HLW_Read32(0x64) == 0xFFFFFFFF && HLW_Read32(0x194) == 0xFFFFFFFF);
    LogClear();
    CHECK(HLW_Read32(0x200) == 0);
    CHECK(LogContains("unknown register"));
}

// ================================================================== PI, MI and the dispatcher
static void TestMmio()
{
    std::printf("PI/MI/mmio: dispatch by block and width\n");
    CHECK(mmio_read32(0xCC00302C) == 0x246500B1);   // the revision word
    // the PI cause: write 1 to clear in the low 16 bits; the reset button bit stays
    PI_SetInterrupt(INT_CAUSE_DI | INT_CAUSE_WII_IPC, true);
    CHECK(PiCause() & INT_CAUSE_RST_BUTTON);
    mmio_write32(0xCC003000, 0xFFFFFFFF);
    CHECK(!(PiCause() & INT_CAUSE_DI));
    CHECK(PiCause() & INT_CAUSE_WII_IPC);
    CHECK(PiCause() & INT_CAUSE_RST_BUTTON);
    PI_SetInterrupt(INT_CAUSE_WII_IPC, false);
    // the FIFO registers, masked; the FIFO reset
    mmio_write32(0xCC00300C, 0x00123456);
    CHECK(mmio_read32(0xCC00300C) == 0x00123440);
    mmio_write32(0xCC003018, 1);
    CHECK(s_fifoResets == 1);
    // one address in every block
    CHECK(mmio_read16(0xCC000010) == 0x1010);                 // CP
    CHECK(mmio_read16(0xCC001004) == 0x2004);                 // PE
    CHECK(mmio_read16(0xCC002006) == VI_Read16(0x06));        // VI
    mmio_write16(0xCC00401C, 0xBEEF);                         // MI
    CHECK(mmio_read16(0xCC00401C) == 0xBEEF && MI_Read16(0x1C) == 0xBEEF);
    CHECK(mmio_read16(0xCC005016) == DSP_Read16(0x16));       // DSP
    CHECK(mmio_read32(0xCC006004) == 0xD1000004);             // DI
    mmio_write32(0xCC006430, 0x00FF0000);                     // SI poll
    CHECK(SI_Read32(0x30) == 0x00FF0000);
    mmio_write32(0xCC006810, 0x0BADF00D);                     // EXI channel 0 DATA
    CHECK(EXI_Read32(0x10) == 0x0BADF00D);
    mmio_write32(0xCC006C04, 0x00007777);                     // AI volume
    CHECK(AI_Read32(0x04) == 0x7777);
    // the Wii mirrors of the 0xCC006xxx page, the command port, Hollywood, the EFB, unknown
    CHECK(mmio_read32(0xCD006008) == 0xD1000008);             // HLW_DI
    CHECK(mmio_read32(0xCD006430) == 0x00FF0000);             // SI
    CHECK(mmio_read32(0xCD006810) == 0x0BADF00D);             // EXI
    CHECK(mmio_read32(0xCD006C04) == 0x7777);                 // AI
    s_trace.clear();
    mmio_write32(0xCD008000, 0x61000000);
    mmio_write32(0xCC008000, 0x62000000);
    CHECK(s_trace.size() == 2 && s_trace[0] == "FIFO32 61000000" && s_trace[1] == "FIFO32 62000000");
    HLW_Write32(0xC0, 0x4321);
    CHECK(mmio_read32(0xCD0000C0) == 0x4321);                 // Hollywood
    CHECK(mmio_read32(0xCD8000C0) == 0x4321);                 // (anything else in 0xCD: its low 10 bits)
    CHECK(mmio_read32(0xC8001000) == (0xC8001000u ^ 0x5A5A5A5Au));   // EFB
    s_trace.clear();
    mmio_write32(0xC8002000, 0x00FF00FF);
    CHECK(s_trace.size() == 1 && s_trace[0] == "EFB w c8002000 00ff00ff");
    LogClear();
    CHECK(mmio_read32(0xCC00F000) == 0);                      // unknown
    CHECK(LogContains("unmapped"));
    // widths: generic and lowered give the same register sequence
    s_trace.clear();
    mmio_write32(0xCC000020, 0x11112222);
    const std::vector<std::string> generic = s_trace;
    CHECK(generic.size() == 2 && generic[0] == "CP w 20 1111" && generic[1] == "CP w 22 2222");
    s_trace.clear();
    g_ppcHw.write32[PPC_HW_CP](0xCC000020, 0x11112222);
    CHECK(s_trace == generic);
    const uint32_t r32 = mmio_read32(0xCC000030);
    CHECK(r32 == ((0x1030u << 16) | 0x1032u));
    CHECK(g_ppcHw.read32[PPC_HW_CP](0xCC000030) == r32);
    // a 16-bit write to a 32-bit block: read-modify-write of the aligned word
    mmio_write32(0xCC003004, 0xAAAA5555);
    mmio_write16(0xCC003006, 0x00FF);
    CHECK(PI_Read32(0x04) == 0xAAAA00FF);
    g_ppcHw.write16[PPC_HW_PI](0xCC003004, 0x1234);
    CHECK(PI_Read32(0x04) == 0x123400FF);
    CHECK(mmio_read16(0xCC003004) == 0x1234 && mmio_read16(0xCC003006) == 0x00FF);
    CHECK(g_ppcHw.read16[PPC_HW_PI](0xCC003006) == 0x00FF);
    PI_Write32(0x04, 0);
    // bytes: a read from the halfword, a write warned about and merged into it
    CHECK(mmio_read8(0xCC00401C) == 0xBE && mmio_read8(0xCC00401D) == 0xEF);
    LogClear();
    mmio_write8(0xCC00401D, 0x01);
    CHECK(MI_Read16(0x1C) == 0xBE01);
    CHECK(LogContains("byte write"));
    s_trace.clear();
    mmio_write8(0xCC008000, 0x61);
    mmio_write16(0xCC008000, 0x6162);
    CHECK(s_trace.size() == 2 && s_trace[0] == "FIFO8 61" && s_trace[1] == "FIFO16 6162");
    // MI outside its 0x100 bytes: reads 0, writes ignored
    MI_Write16(0x200, 5);
    CHECK(MI_Read16(0x200) == 0);
    // the reset code
    LogClear();
    PI_Write32(0x24, 0x80000000);
    CHECK(PI_Read32(0x24) == 0x80000000 && LogContains("reset code"));
    // Hollywood registers at offset 0x100 and up are reached through the 32-bit entry points
    mmio_write32(0xCD000194, 0x12345678);
    CHECK(HLW_Read32(0x194) == 0x12345678);
    CHECK(mmio_read32(0xCD000194) == 0x12345678);
    mmio_write32(0xCD000194, 0xFFFFFFFF);
    LogClear();
    CHECK(mmio_read32(0xCD000180) == 0);
    mmio_write32(0xCD000180, 1);
    CHECK(!LogContains("unknown register"));
    // a 32-bit read of the DSP's mailbox with a mail waiting: the whole mail, bit 31 set (the
    // high half is read first; the low half takes the mail)
    while (DSP_Read16(0x04) & 0x8000) (void)DSP_Read16(0x06);
    DSP_PushMail(0x9ABC1234, false, 0);
    CHECK(mmio_read32(0xCC005004) == 0x9ABC1234);
    CHECK(DSP_Read16(0x04) == 0x1ABC);   // (taken)
    // the reset button's bit (16) in the mask, the button's bit 1 (not pressed): nothing pending
    PI_Write32(0x04, INT_CAUSE_RST_BUTTON);
    CHECK(PiCause() & INT_CAUSE_RST_BUTTON);
    CHECK(!HW_PIInterruptPending());
    PI_Write32(0x04, 0);
    // the FIFO pointers keep 0x1FFFFFE0 of a written 0xFFFFFFFF
    PI_Write32(0x0C, 0xFFFFFFFF);
    CHECK(PI_Read32(0x0C) == 0x1FFFFFE0);
    PI_Write32(0x10, 0xFFFFFFFF);
    CHECK(PI_Read32(0x10) == 0x1FFFFFE0);
    PI_Write32(0x14, 0xFFFFFFFF);
    CHECK(PI_Read32(0x14) == 0x1FFFFFE0);
    PI_Write32(0x0C, 0);
    PI_Write32(0x10, 0);
    PI_Write32(0x14, 0);
}

// ================================================================== SI
static uint32_t SrBitOf(int ch, int bit) { return 1u << (24 - 8 * ch + bit); }

static void TestSi()
{
    std::printf("SI: registers\n");
    // the I/O buffer, big-endian, and an unaligned offset into it
    SI_Write32(0x80, 0x01020304);
    CHECK(SI_Read32(0x80) == 0x01020304);
    CHECK(SI_Read32(0x82) == 0x01020304);
    // the input words are writable (as old)
    SI_Write32(0x0C + 4, 0xAAAA0000);
    SI_Write32(0x0C + 8, 0x0000BBBB);
    CHECK(SI_Read32(0x0C + 4) == 0xAAAA0000 && SI_Read32(0x0C + 8) == 0x0000BBBB);
    // a poll with no controller: NOREP; SISR: NOREP written as 1 clears, a 0 leaves it
    SI_Poll();
    CHECK(SI_Read32(0x38) & SrBitOf(1, 3));
    SI_Write32(0x38, 0);
    CHECK(SI_Read32(0x38) & SrBitOf(1, 3));
    SI_Write32(0x38, SrBitOf(1, 3));
    CHECK(!(SI_Read32(0x38) & SrBitOf(1, 3)));
    // the controller in channel 2 answered the poll: RDST, and RDSTINT with its mask; reading
    // its answer clears RDST (Dolphin) and with it the interrupt
    PI_Write32(0x04, INT_CAUSE_SI);
    SI_Write32(0x34, 1u << 27);   // RDSTINTMSK
    CHECK(SI_Read32(0x38) & SrBitOf(2, 5));
    CHECK(!(SI_Read32(0x38) & SrBitOf(2, 3)));
    CHECK(SI_Read32(0x34) & (1u << 28));
    CHECK(PiCause() & INT_CAUSE_SI);
    (void)SI_Read32(0x18 + 8);   // (channel 2's low word)
    CHECK(!(SI_Read32(0x38) & SrBitOf(2, 5)));
    CHECK(!(SI_Read32(0x34) & (1u << 28)));
    CHECK(!(PiCause() & INT_CAUSE_SI));
    SI_Poll();
    (void)SI_Read32(0x18 + 4);   // (the high word clears it too)
    CHECK(!(SI_Read32(0x38) & SrBitOf(2, 5)));
    // COMCSR: the writable fields take the written value
    SI_Write32(0x34, (1u << 30) | (3u << 1) | (0x7Fu << 8) | (0x7Fu << 16) | (1u << 27));
    const uint32_t csr = SI_Read32(0x34);
    CHECK((csr & ((3u << 1) | (0x7Fu << 8) | (0x7Fu << 16))) == ((3u << 1) | (0x7Fu << 8) | (0x7Fu << 16)));
    CHECK((csr & (1u << 30)) && (csr & (1u << 27)));
    // a transfer to channel 0 (no controller): it completes, TCINT set; TCINT written as 1 clears
    SI_Write32(0x80, 0x00000000);
    SI_Write32(0x34, (1u << 30) | (1u << 8) | (1u << 16) | 1);
    CHECK(!(SI_Read32(0x34) & 1));
    CHECK(SI_Read32(0x34) & (1u << 31));
    SI_Write32(0x34, (1u << 30) | (1u << 31));
    CHECK(!(SI_Read32(0x34) & (1u << 31)));
    // the poll and EXI clock registers
    SI_Write32(0x30, 0x00F0F000);
    CHECK(SI_Read32(0x30) == 0x00F0F000);
    SI_Write32(0x3C, 1);
    CHECK(SI_Read32(0x3C) == 1);
    // the output words, and WR: the commands sent, WRST clear
    SI_Write32(0x00, 0x00400300);
    CHECK(SI_Read32(0x00) == 0x00400300);
    SI_Write32(0x38, 1u << 31);
    CHECK(!(SI_Read32(0x38) & SrBitOf(0, 4)));
    // A GBA in port 2 (channel 1; the integrated GBA's stand-in) whose answer is still coming
    // over the cable: the transfer stays started, and a second TSTART meanwhile starts nothing
    // (no command, no second "transfer pending" run); the answer then completes the first one
    const int typeBefore = g_config.controllerType[1];
    g_config.controllerType[1] = 7;   // ("gba_emu")
    s_gbaStub = true;
    s_gbaCommands = 0;
    SI_Write32(0x80, 0x00000000);   // (the status command, 0x00)
    const uint32_t xfer = (1u << 1) | (3u << 8) | (1u << 16) | 1;   // channel 1, 3 in, 1 out, TSTART
    SI_Write32(0x34, xfer);
    CHECK(s_gbaCommands == 1);
    CHECK(SI_Read32(0x34) & 1);
    CHECK(QueuedCount("SI transfer pending") == 1);
    SI_Write32(0x34, xfer);
    CHECK(s_gbaCommands == 1);
    CHECK(QueuedCount("SI transfer pending") == 1);
    RunFor(TB_FREQ / 1000);
    CHECK(!(SI_Read32(0x34) & 1));
    CHECK(SI_Read32(0x34) & (1u << 31));
    CHECK(SI_Read32(0x80) == 0x00040000);   // (the GBA's ID and status)
    SI_Write32(0x34, 1u << 31);
    s_gbaStub = false;
    g_config.controllerType[1] = typeBefore;
}

// The link cable's TCP ports: many connections leave a few open, and one that has gone again doesn't take
// the place of a real GBA behind it
static void TestGbaLink()
{
    std::printf("SI: GBA link cable over TCP\n");
    const int typeBefore = g_config.controllerType[1];
    g_config.controllerType[1] = 6;   // ("gba")
    const uint32_t xfer = (1u << 1) | (3u << 8) | (1u << 16) | 1;
    const auto status = [&] {   // the status command to port 2; whether something answered
        SI_Write32(0x80, 0x00000000);
        SI_Write32(0x34, xfer);
        RunFor(TB_FREQ / 1000);
        const bool answered = !(SI_Read32(0x34) & (1u << 29));   // (COMERR)
        SI_Write32(0x34, 1u << 31);
        return answered;
    };
    const auto call = [](int count, bool gone) {
        std::unique_lock g(s_netLock);
        const int until = s_netTaken + count;
        s_netCallers.insert(s_netCallers.end(), (size_t)count, TcpSocket{ gone, {} });
        for (int i = 0; i < 6000 && s_netTaken < until; i++)
        {
            g.unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            g.lock();
        }
        CHECK(s_netTaken == until);
    };
    CHECK(!status());   // (nobody there; the ports are open from here on)
    call(2000, false);
    call(1, true);      // (after it the 2000th is in the queue as well)
    {
        std::lock_guard g(s_netLock);
        CHECK(s_netOpen <= 5);   // (four waiting, one perhaps about to be closed)
    }
    call(3, true);
    call(1, false);     // three that have gone again, then a real one
    CHECK(status());
    CHECK(SI_Read32(0x80) == 0x00040000);
    {
        std::lock_guard g(s_netLock);
        CHECK(s_netOpen == 1);   // (those that had gone were let go of)
    }
    g_config.controllerType[1] = typeBefore;
}

// ================================================================== XFB YUYV (follow-up 156)
// A frame the CPU wrote into the XFB, turned to RGBA: even and odd widths. The output sits in a
// buffer of exactly w * h words with a guard word after it; an odd width must not write past the
// last row (it used to write one word past the buffer).
static void TestXfbYuyv()
{
    std::printf("XFB YUYV: edges\n");
    for (uint32_t w : { 4u, 3u, 1u, 5u })
    {
        const uint32_t h = 2;
        std::vector<uint8_t> src((size_t)w * h * 2 + 8, 0);   // (a spare group: the last odd pixel reads its pair's second half)
        for (size_t i = 0; i < src.size(); i++) src[i] = (uint8_t)(16 + 7 * i);
        const uint32_t guard = 0xDEADBEEFu;
        std::vector<uint32_t> out((size_t)w * h + 1, guard);
        XfbYuyvToRgba(src.data(), w, h, out.data());
        CHECK(out[(size_t)w * h] == guard);   // nothing past the last pixel
        bool allWritten = true;
        for (size_t i = 0; i < (size_t)w * h; i++)
            if ((out[i] >> 24) != 0xFF) allWritten = false;
        CHECK(allWritten);   // every pixel of the frame, including the last odd one
        // a known pixel: Y 235 U 128 V 128 is white, Y 16 is black
        std::vector<uint8_t> white = { 235, 128, 235, 128, 235, 128, 235, 128 };
        std::vector<uint32_t> two((size_t)(w | 1) + 1, guard);
        XfbYuyvToRgba(white.data(), 1, 1, two.data());
        CHECK(two[0] == 0xFFFFFFFFu && two[1] == guard);
    }
}

// ================================================================== cpu/code_shape.cpp
// Made-up code, and the same hash as tools/tests/test_code_shape.py has
static void TestCodeShape()
{
    Sha256 sha;
    sha.Add((const uint8_t*)"abc", 3);   // (FIPS 180-4's own example)
    CHECK(sha.Hex() == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    static constexpr CodeShape shape(24, "3-4b 6h 8s 10d 12n 14x 16-18u", 0x71f99647103a746f, 0x2afaff6b7a86f06a);
    uint32_t code[24], x = 0x1234567;
    for (uint32_t& w : code) w = x = x * 1103515245 + 12345;
    code[3] = 0x48001231;
    code[4] = 0x4BFFF001;
    const uint32_t at = 0x80004000;
    const auto put = [&](uint32_t f) {
        for (uint32_t i = 0; i < 24; i++) Write32(f + 4 * i, code[i]);
    };
    // whether it still matches with some bits of a word changed
    const auto with = [&](uint32_t i, uint32_t bits) {
        put(at);
        Write32(at + 4 * i, code[i] ^ bits);
        return CodeIs(at, shape);
    };
    put(at);
    CHECK(CodeIs(at, shape));
    CHECK(!CodeIs(at + 4, shape));
    // each kind of varying word: the bits that may change, and one that may not
    CHECK(with(3, 0x03FFFFFC) && !with(3, 1) && !with(4, 2));
    CHECK(with(6, 0xFFFF) && !with(6, 0x10000));
    CHECK(with(8, 0x001FFFFF) && !with(8, 0x00200000));
    CHECK(with(10, 0x03E0FFFF) && !with(10, 0x00010000));
    CHECK(with(12, 0xF) && !with(12, 0x10));
    CHECK(with(14, 0xFFFFFFFF));
    // one changed word
    for (uint32_t i : { 0u, 5u, 15u, 16u, 19u, 23u }) CHECK(!with(i, 1) && !with(i, 0x80000000));
    // the words that come in any order
    put(at);
    Write32(at + 4 * 16, code[18]);
    Write32(at + 4 * 18, code[16]);
    CHECK(CodeIs(at, shape));
    Write32(at + 4 * 18, code[19]);
    Write32(at + 4 * 19, code[16]);
    CHECK(!CodeIs(at, shape));
    // up to the last word of memory; and cut short there, where reading on would be a fault
    const uint32_t end = 0x90000000 + MEM2_SIZE;
    put(end - 4 * 24);
    CHECK(CodeIs(end - 4 * 24, shape));
    for (uint32_t n : { 1u, 4u, 5u, 23u })
    {
        for (uint32_t i = 0; i < n; i++) Write32(end - 4 * n + 4 * i, code[i]);
        CHECK(!CodeIs(end - 4 * n, shape));
    }
    // code read another way (a game's virtual memory)
    CHECK(CodeIs(0x7F000000, shape, [](uint32_t a) { return Read32(a - 0x7F000000 + 0x80004000 + 0x1000); }) == false);
    put(at + 0x1000);
    CHECK(CodeIs(0x7F000000, shape, [](uint32_t a) { return Read32(a - 0x7F000000 + 0x80004000 + 0x1000); }));

    // where each memory ends (the reader gives the code wherever it is asked for, so nothing has to
    // be mapped there): up to the last word, and not one word further
    static uint32_t s_code[24], s_at;
    std::copy(code, code + 24, s_code);
    const auto fits = [](uint32_t f) {
        s_at = f;
        return CodeIs(f, shape, [](uint32_t a) { return s_code[(a - s_at) / 4]; });
    };
    constexpr uint32_t kSize = 4 * 24, kMain = MEM1_MAP_SIZE * MEM1_MIRRORS;   // (main memory with its copies)
    for (uint32_t segment : { 0u, 0x80000000u, 0xC0000000u })
    {
        CHECK(fits(segment + kMain - kSize) && !fits(segment + kMain - kSize + 4) && !fits(segment + kMain - 4));
        CHECK(fits(segment + 0x10000000 + MEM2_SIZE - kSize) && !fits(segment + 0x10000000 + MEM2_SIZE - kSize + 4));
        for (uint32_t copy = MEM1_MAP_SIZE; copy < kMain; copy += MEM1_MAP_SIZE) CHECK(fits(segment + copy - 8));
        CHECK(fits(segment + (24u << 20) - 8));
    }
    CHECK(fits(0x80000000 - kSize) && !fits(0x80000000 - kSize + 4));   // (the virtual memory window)

    // 13, 14 and 15 words: with 14 (56 bytes) the hash's own length no longer fits its last block
    static constexpr CodeShape shapes[] = { { 13, "1h", 0xc5113eea87af5926, 0x27c273bd7c872fd9 },
                                            { 14, "1h", 0xf4416461bdd2ef0d, 0xd580127524f4b0ca },
                                            { 15, "1h", 0x19f44aaf80d6aa6c, 0x785d58c8e0cd9074 } };
    x = 0x2468ACE;
    for (uint32_t i = 0; i < 15; i++) Write32(at + 4 * i, x = x * 1103515245 + 12345);
    for (const CodeShape& s : shapes) CHECK(CodeIs(at, s));
}

// A card in slot B alone uses the folder "Card A", and it takes the old card file too. The cards are opened once per
// program, so this is a run of its own (main starts it)
static void TestCardAloneInB()
{
    g_config.gcSlotB = 1;
    const std::filesystem::path raw = std::filesystem::path(IOS_NandRoot()) / "memcard" / "ZHBE01_A.raw";
    std::filesystem::create_directories(raw.parent_path());
    const std::vector<uint8_t> before = TestCard('r');
    std::ofstream(raw, std::ios::binary).write((const char*)before.data(), (std::streamsize)before.size());
    EXI_Write32(0x14, 1u << 7);
    EXI_Write32(0x14, 0);
    CHECK(OnDisk() == "rr" && !std::filesystem::exists(raw) && std::filesystem::exists(raw.string() + ".converted"));
}

// An old card file whose saves were moved by an earlier start, which couldn't rename it (hw/old_card.h): renamed now, and the save the
// game has deleted meanwhile doesn't come back. A run of its own too
static void TestCardMovedBefore()
{
    g_config.gcSlotA = 1;
    const std::filesystem::path raw = std::filesystem::path(IOS_NandRoot()) / "memcard" / "ZHBE01_A.raw";
    std::filesystem::create_directories(raw.parent_path());
    std::vector<uint8_t> card = TestCard('r');
    std::ofstream(raw, std::ios::binary).write((const char*)card.data(), (std::streamsize)card.size());
    {
        gci::OldCard earlier;
        std::vector<std::string> notes;
        g_saveFileFailRename = [](const std::filesystem::path&, const std::filesystem::path& to) { return to.extension() == ".converted"; };
        CHECK(earlier.Open(raw, card, notes) && !earlier.Finish(notes, 0) && std::filesystem::exists(raw.string() + ".moved"));
        g_saveFileFailRename = nullptr;
    }
    EXI_Write32(0x00, 1u << 7);
    EXI_Write32(0x00, 0);
    CHECK(OnDisk() == "" && !std::filesystem::exists(raw) && std::filesystem::exists(raw.string() + ".converted") && !std::filesystem::exists(raw.string() + ".moved"));
}

int main(int argc, char** argv)
{
    const bool aloneInB = argc == 2 && std::string(argv[1]) == "--card-alone-in-b";
    const bool movedBefore = argc == 2 && std::string(argv[1]) == "--card-moved-before";
    // guest memory: MEM1 and MEM2 in a 4 GiB reservation, as the program has it
#ifndef _WIN32
    void* m = mmap(nullptr, 0x100000000ull, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED)
    {
        std::printf("FAILED: no guest memory\n");
        return 1;
    }
    g_base = (uint8_t*)m;
#else
    g_base = (uint8_t*)VirtualAlloc(nullptr, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS);
    VirtualAlloc(g_base + 0x80000000u, MEM1_SIZE, MEM_COMMIT, PAGE_READWRITE);
    VirtualAlloc(g_base + 0x90000000u, MEM2_SIZE, MEM_COMMIT, PAGE_READWRITE);
#endif
    TB_FREQ = 40500000;   // a GameCube's timebase
    g_isGameCube = true;
    g_config.gcSlotA = 0;   // (nothing in the memory card slots)
    g_config.gcSlotB = 0;

    HW_Init();
    if (aloneInB || movedBefore)
    {
        if (aloneInB) TestCardAloneInB();
        else TestCardMovedBefore();
        std::error_code ec;
        std::filesystem::remove_all(IOS_NandRoot(), ec);
        return TestSummary();
    }
    for (const char* run : { "--card-alone-in-b", "--card-moved-before" })
    {
        std::string alone = "\"" + std::string(argv[0]) + "\" " + run;
#ifdef _WIN32
        alone = "\"" + alone + "\"";
#endif
        std::fflush(stdout);
        CHECK(std::system(alone.c_str()) == 0);
    }
    TestCardStop();   // (first: the cards are opened once, as the settings are then)
    TestViInit();
    TestDspMail();
    TestDspBoot();
    TestDspControl();
    TestDspResetDropsIrq();
    TestDspIntMasks();
    TestAram();
    TestAudioDma();
    TestAudioDmaReload();
    TestAudioDmaCatchUp();
    TestAiStreaming();
    TestVi();
    TestExi();
    TestHollywood();
    TestMmio();
    TestSi();
    TestGbaLink();
    TestXfbYuyv();
    TestCodeShape();
    std::error_code ec;
    std::filesystem::remove_all(IOS_NandRoot(), ec);
    return TestSummary();
}
