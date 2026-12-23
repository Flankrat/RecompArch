// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_gx_fifo_test: the command processor's FIFO, its breakpoint and the FIFO reset
// (runtime/gx/gx_fifo.cpp, #included whole so its file-private state is reachable), driven by the
// register sequences a game's GX library writes, with stand-ins for the processor interface and
// the renderer. The commands are NOPs (0x00), run at once on this thread (no GX
// thread, but for the last test).
//
// The two sequences after a FIFO reset are the ones Call of Duty 2: Big Red One and Spider-Man 2
// froze in (Dec 15 2026, one run each): same FIFO, same breakpoint addresses.
#include "gx/gx_fifo.cpp"

#include <cstdio>

static int g_checks = 0, g_fails = 0;
#define CHECK(c)                                                    \
    do                                                              \
    {                                                               \
        g_checks++;                                                 \
        if (!(c))                                                   \
        {                                                           \
            g_fails++;                                              \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);     \
        }                                                           \
    } while (0)

// ---------------------------------------------------------------- stand-ins
static std::vector<uint8_t> s_ram(0x02000000);
uint8_t* g_base = nullptr;
bool g_isGameCube = true;
static uint32_t s_piBase = 0, s_piEnd = 0, s_piWptr = 0;
static bool s_cpInterrupt = false;
uint32_t PI_GetFifoBase() { return s_piBase; }
uint32_t PI_GetFifoEnd() { return s_piEnd; }
uint32_t PI_GetFifoWptr() { return s_piWptr; }
void PI_SetFifoWptr(uint32_t v) { s_piWptr = v; }
uint32_t PI_Read32(uint32_t) { return s_cpInterrupt ? (uint32_t)INT_CAUSE_CP : 0u; }
void PI_SetInterrupt(uint32_t cause, bool set)
{
    if (cause == INT_CAUSE_CP) s_cpInterrupt = set;
}
void GX_PipeTake() {}
std::atomic<uint32_t> g_efbPokeStaged{ 0 };
void EFB_FlushPokesNow() {}
bool g_fifoRecording = false;
void FifoRec_OnCommands(const uint8_t*, size_t) {}
// (TestIdleHandOver: the game's thread is in the middle of recording graphics calls)
static std::atomic<bool> s_recording{ false };
static std::atomic<int> s_idleCalls{ 0 }, s_idleWhileRecording{ 0 };
bool Gfx_CallsRecorded() { return true; }
void Gfx_ThreadDone(bool)
{
    s_idleCalls++;
    if (s_recording.load()) s_idleWhileRecording++;
}
void NativeReport_GxPipe(bool) {}
void* Platform_AllocPages(size_t n) { return calloc(1, n); }
PlatformEvent::PlatformEvent() : impl(nullptr) {}
PlatformEvent::~PlatformEvent() {}
void PlatformEvent::Set() {}
void PlatformEvent::Wait(uint32_t) {}
void Thread_SetName(const char*) {}
void Crash_SetGxThread() {}
void Render_Draw(int, int, uint32_t, const uint8_t*, const VertexLayout&) {}
void Render_Flush() {}
void Render_FlushRamCopies() {}
void Render_OnBP(uint32_t, uint32_t, uint32_t) {}
void Render_OnCP(uint32_t) {}
void Render_OnXF(uint32_t, uint32_t) {}
uint16_t Render_ReadBBox(uint32_t) { return 0; }
uint16_t Render_ReadPerfCounter(uint32_t) { return 0; }
void Log_Write(int, const std::string&) {}
[[noreturn]] void Fatal(const std::string& text)
{
    printf("FATAL %s\n", text.c_str());
    exit(3);
}
namespace gxstats
{
bool g_on = false;
thread_local bool t_gx = false;
std::atomic<uint64_t> g_counts[(int)GxCount::Count];
void Switch(GxStep, GxStep&) {}
void Restore(GxStep) {}
void Tick() {}
void AddWait(GameWait, double) {}
}

// ---------------------------------------------------------------- a game's GX library
// The control register's copy the library keeps (__GXData->cpEnable), and what it writes
static uint16_t s_enable = 0;
static uint32_t s_base = 0, s_end = 0;   // the FIFO (its base, and its end as the SDK sets it)
static void Control(int v)
{
    s_enable = (uint16_t)v;
    CP_Write16(0x02, s_enable);
}
static void Register32(uint32_t off, uint32_t v)
{
    CP_Write16(off, (uint16_t)v);
    CP_Write16(off + 2, (uint16_t)(v >> 16));
}
// GXSetCPUFifo and GXSetGPFifo of the same FIFO, set empty at wptr
static void SetFifo(uint32_t base, uint32_t size, uint32_t wptr)
{
    s_base = base;
    s_end = base + size - 4;
    s_piBase = base;
    s_piEnd = s_end & 0x1FFFFFE0;
    s_piWptr = wptr;
    Control(s_enable & ~0x1);   // GP reads off
    Control(s_enable & ~0xC);
    Register32(0x20, base);
    Register32(0x24, s_end);
    Register32(0x30, 0);
    Register32(0x34, wptr);
    Register32(0x38, wptr);
    Register32(0x28, size - 0x4000);
    Register32(0x2C, (size / 2) & ~31u);
    Control(s_enable | 0x14);   // linked, overflow interrupt on
    Control(s_enable | 0x1);    // GP reads on
}
static void EnableBreakPt(uint32_t bp)
{
    Control(s_enable & ~0x1);
    Register32(0x3C, bp);
    Control(s_enable | 0x22);
    Control(s_enable | 0x1);
}
static void DisableBreakPt() { Control(s_enable & ~0x22); }
// The library's CP interrupt handler at a breakpoint: its interrupt off, the breakpoint left on
static void BreakPointInterrupt() { Control(s_enable & ~0x20); }
static void Put(uint32_t bytes)
{
    static const std::vector<uint8_t> nops(0x10000, 0);
    while (bytes)
    {
        const uint32_t n = std::min<uint32_t>(bytes, (uint32_t)nops.size());
        GPFifo_WriteBytes(nops.data(), n);
        bytes -= n;
    }
}
// Part of a burst that never reaches the FIFO: the pipe redirected, then reset (WPAR)
static void Orphan(uint32_t bytes)
{
    Put(bytes);
    GX_ResetGatherPipe();
}
// The write pointer as the game reads it (GXGetFifoPtrs)
static uint32_t ReadWritePointer()
{
    GX_NoteWptrRead(s_piWptr);
    return s_piWptr;
}
static bool ReadIdle() { return (CP_Read16(0x00) & 0x4) != 0; }
static bool BreakPointHit() { return (CP_Read16(0x00) & 0x10) != 0; }
// FIFO bytes from the write pointer forwards to an address
static uint32_t UpTo(uint32_t address)
{
    const uint32_t size = s_piEnd - s_base + 32;
    return address >= s_piWptr ? address - s_piWptr : address + size - s_piWptr;
}
// GXAbortFrame of the older libraries (Spider-Man 2: 80388CEC, 803874F0): the PI FIFO reset, then
// the FIFO set empty at its base twice; the breakpoint stays as it is in the library's copy
static void AbortFrame()
{
    GX_ResetFifo();
    SetFifo(s_base, s_end + 4 - s_base, s_base);
    SetFifo(s_base, s_end + 4 - s_base, s_base);
}

// ---------------------------------------------------------------- the tests
// A frame's end: the GP stops there until the breakpoint goes off
static void FrameEnd()
{
    s_enable = 0;
    SetFifo(0x00100000, 0x10000, 0x00100000);
    Put(0x400);
    const uint32_t end = ReadWritePointer();
    EnableBreakPt(end);
    CHECK(BreakPointHit() && s_cpInterrupt);
    BreakPointInterrupt();
    CHECK(!s_cpInterrupt);
    Put(0x200);
    CHECK(!ReadIdle());
    DisableBreakPt();
    CHECK(ReadIdle() && !BreakPointHit());
}

// A breakpoint ahead of the write pointer stops the GP exactly there, whatever was orphaned
// during the lap before or is orphaned on the way
static void AheadOfWritePointer(int orphansBefore, int orphansAfter)
{
    s_enable = 0;
    SetFifo(0x00200000, 0x10000, 0x00200000);
    for (int i = 0; i < orphansBefore; i++)
    {
        Put(0x100);
        Orphan(20);
    }
    SetFifo(0x00200000, 0x10000, 0x00200000);   // (set empty again: GXInit)
    Put(0x40);
    const uint32_t address = 0x00200800;
    EnableBreakPt(address);
    CHECK(!BreakPointHit());
    for (int i = 0; i < orphansAfter; i++)
    {
        Put(0x20);
        Orphan(12);
        CHECK(!BreakPointHit() && ReadIdle());
    }
    Put(UpTo(address) - 0x20);
    CHECK(!BreakPointHit() && ReadIdle());
    Put(0x20);
    CHECK(BreakPointHit());
    CHECK(s_gpStopAt.load() == s_streamW.load());
    Put(0x80);
    CHECK(!ReadIdle());
    DisableBreakPt();
    CHECK(ReadIdle());
}

// The PI FIFO reset turns the command processor's reads, breakpoint and interrupts off and lets
// a held GP go (Dolphin, CommandProcessorManager::ResetFifo)
static void ResetClearsControl()
{
    s_enable = 0;
    SetFifo(0x00300000, 0x10000, 0x00300000);
    Put(0x100);
    EnableBreakPt(ReadWritePointer());
    Put(0x100);
    CHECK(BreakPointHit() && s_cpInterrupt && !ReadIdle());
    CP_Write16(0x06, 5);
    GX_ResetFifo();
    CHECK(CP_Read16(0x02) == 0x0010);
    CHECK(CP_Read16(0x06) == 0);
    CHECK(!BreakPointHit() && !s_cpInterrupt);
    CHECK(((uint32_t)CP_Read16(0x2A) << 16 | CP_Read16(0x28)) == 0x03FFFFE0);
    CHECK(CP_Read16(0x2C) == 0 && CP_Read16(0x2E) == 0);
}

// ... and forgets every stream position from before it. The games set the FIFO up again right after a
// reset, which hides one that is kept until something else goes between the two
static void ResetForgetsPositions()
{
    s_enable = 0;
    SetFifo(0x00300000, 0x10000, 0x00300000);
    Put(0x100);
    Orphan(20);
    EnableBreakPt(ReadWritePointer());
    Put(0x100);
    DisableBreakPt();   // (the GP was let go from there)
    CHECK(s_releasedAt >= 0 && s_releasedMax >= 0 && !s_orphans.empty());
    EnableBreakPt(ReadWritePointer());
    Put(0x100);
    CHECK(s_gpStopAt.load() >= 0 && s_cpInterrupt);
    GX_ResetFifo();
    CHECK(s_gpStopAt.load() == -1);
    CHECK(s_releasedAt == -1 && s_releasedMax == -1);
    CHECK(s_orphans.empty());
    CHECK(!s_cpInterrupt);   // (taken back at once, not at the next register the game writes)
    CHECK(FromBeforeReset(s_wptrReads[(s_wptrReadCount - 1) % std::size(s_wptrReads)]));
    // a breakpoint the GP hasn't come to yet
    SetFifo(0x00300000, 0x10000, 0x00300000);
    Put(0x40);
    EnableBreakPt(0x00300800);
    CHECK(s_breakAt.load() >= 0 && !BreakPointHit());
    GX_ResetFifo();
    CHECK(s_breakAt.load() == -1);
}

// The frame loop of Treyarch's engine up to a movie's end, the write pointer then at `wanted`:
// redirected pipes orphan bytes on the way, and the GP is held at the last frame's end
static uint32_t MovieFrames(uint32_t base, uint32_t size, uint32_t wanted, int orphans)
{
    s_enable = 0;
    SetFifo(base, size, base);
    Put(size);   // (one lap, so that the FIFO has been round)
    for (int i = 0; i < orphans; i++)
    {
        Put(0x200);
        Orphan(26);
    }
    Put(UpTo(wanted));
    const uint32_t end = ReadWritePointer();
    EnableBreakPt(end);
    BreakPointInterrupt();
    return end;
}

// Call of Duty 2 (its level's start): the old breakpoint is 0xD60 into the FIFO, past GXInit's
// 0x8C0 bytes; the stop, worked out 1,595 orphaned bytes too early, fell among them
static void CallOfDuty2()
{
    const uint32_t base = 0x00AFFAC0, size = 0x00B636BC - base + 4;
    const uint32_t frameEnd = MovieFrames(base, size, base + 0xD60, 61);
    Put(118);
    CHECK(!ReadIdle());
    AbortFrame();
    Put(0x8C0);   // GXInit
    CHECK(ReadIdle());
    EnableBreakPt(frameEnd + 0x40);   // the retrace callback: the next frame's end, saved before
    if (s_cpInterrupt) BreakPointInterrupt();
    CHECK(ReadIdle());
    // and the new frames' ends stop the GP as ever
    EnableBreakPt(ReadWritePointer());
    CHECK(BreakPointHit());
    Put(0x100);
    CHECK(!ReadIdle());
}

// Spider-Man 2 (after a boot movie): the old breakpoint is 0x720 into the FIFO, inside GXInit's
// bytes, and the one its retrace callback arms at 0x760
static void SpiderMan2(bool retraceDuringInit)
{
    const uint32_t base = 0x01250080, size = 0x012FA07C - base + 4;
    const uint32_t frameEnd = MovieFrames(base, size, base + 0x720, 162);
    Put(64);
    const uint32_t nextEnd = ReadWritePointer();
    CHECK(nextEnd == frameEnd + 0x40);
    Put(54);
    CHECK(!ReadIdle());
    AbortFrame();
    Put(0x300);
    ReadWritePointer();   // (GXSaveCPUFifo)
    if (retraceDuringInit) EnableBreakPt(nextEnd);
    Put(0x5C0);
    if (s_cpInterrupt) BreakPointInterrupt();
    CHECK(ReadIdle());
    if (!retraceDuringInit) EnableBreakPt(nextEnd);
    if (s_cpInterrupt) BreakPointInterrupt();
    CHECK(ReadIdle());
    EnableBreakPt(ReadWritePointer());
    CHECK(BreakPointHit());
    Put(0x100);
    CHECK(!ReadIdle());
    DisableBreakPt();
    CHECK(ReadIdle());
}

// An address the game reads again after the reset is a new one, also when it had it before
static void SameAddressReadAgain()
{
    s_enable = 0;
    SetFifo(0x00400000, 0x10000, 0x00400000);
    Put(0x800);
    const uint32_t end = ReadWritePointer();
    EnableBreakPt(end);
    BreakPointInterrupt();
    AbortFrame();
    Put(0x800);
    CHECK(ReadWritePointer() == end);
    EnableBreakPt(end);
    CHECK(BreakPointHit());
    Put(0x40);
    CHECK(!ReadIdle());
    DisableBreakPt();
    CHECK(ReadIdle());
}

// ---- the idle GX thread and a frame the game's thread shows (last: it starts the GX thread)
// The game's thread holds the GP's lock while it records graphics calls (Render_PresentVIXFB,
// Render_PresentRamXFB); the GX thread, idle meanwhile, must not hand them over half written
static void TestIdleHandOver()
{
    g_gpuThread = true;
    GX_StartThread();
    CHECK(s_renderThreadLaunched);
    for (int i = 0; i < 50; i++)
    {
        auto lk = GX_SyncGPU();
        s_recording = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        s_recording = false;
    }
    // it does idle, and does hand over, when nobody records
    const int before = s_idleCalls.load();
    for (int i = 0; i < 2000 && s_idleCalls.load() == before; i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(s_idleCalls.load() > before);
    CHECK(s_idleWhileRecording.load() == 0);
}

int main()
{
    g_base = s_ram.data() - 0x80000000ull;
    FrameEnd();
    AheadOfWritePointer(0, 0);
    AheadOfWritePointer(40, 0);
    AheadOfWritePointer(0, 5);
    AheadOfWritePointer(40, 5);
    ResetClearsControl();
    ResetForgetsPositions();
    CallOfDuty2();
    SpiderMan2(false);
    SpiderMan2(true);
    SameAddressReadAgain();
    TestIdleHandOver();
    printf("gx fifo: %d checks, %d failed\n", g_checks, g_fails);
    fflush(stdout);
    std::_Exit(g_fails ? 1 : 0);   // (the GX thread still runs: no destructors under it)
}
