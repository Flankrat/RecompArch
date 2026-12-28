// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_gx_fifo_test: the command processor's FIFO, its breakpoint and the FIFO reset
// (runtime/gx/gx_fifo.cpp, #included whole so its file-private state is reachable), driven by the
// register sequences a game's GX library writes, with stand-ins for the processor interface and
// the renderer. The commands are NOPs (0x00), run at once on this thread (no GX
// thread, but for the last tests). Those run with the real recorder of graphics API calls
// (runtime/gx/gfx_backend.cpp, #included whole too) on a made-up renderer.
//
// The two sequences after a FIFO reset are the ones Call of Duty 2: Big Red One and Spider-Man 2
// froze in (Dec 15 2026, one run each): same FIFO, same breakpoint addresses.
#include "gx/gx_fifo.cpp"
// (its two functions gx_fifo.cpp calls under other names: the tests stand in between)
#define Gfx_CallsRecorded RecorderOn
#define Gfx_ThreadDone RecorderThreadDone
#include "gx/gfx_backend.cpp"
#undef Gfx_CallsRecorded
#undef Gfx_ThreadDone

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
Config g_config;
// The renderer: one that records its calls (Direct3D 11, Vulkan: the real recorder), or OpenGL,
// whose context one thread has at a time, as gx/gfx_opengl.cpp's Acquire and Release hand it on
static std::atomic<bool> s_openGL{ false };
enum class Context
{
    Nobody,
    GxThread,
    GameThread
};
static std::atomic<Context> s_context{ Context::Nobody };
static std::atomic<bool> s_contextWanted{ false };
static std::atomic<int> s_gxThreadDone{ 0 };   // the GX thread's calls
bool Gfx_CallsRecorded() { return !s_openGL.load() && RecorderOn(); }
void Gfx_ThreadDone(bool onlyIfWanted)
{
    if (gxstats::t_gx) s_gxThreadDone++;
    if (!s_openGL.load()) return RecorderThreadDone(onlyIfWanted);
    const Context me = gxstats::t_gx ? Context::GxThread : Context::GameThread;
    if (s_context.load() != me || (onlyIfWanted && !s_contextWanted.load())) return;
    s_contextWanted = false;
    s_context = Context::Nobody;
}
void NativeReport_GxPipe(bool) {}
void* Platform_AllocPages(size_t n) { return calloc(1, n); }
PlatformEvent::PlatformEvent() : impl(nullptr) {}
PlatformEvent::~PlatformEvent() {}
// (the events do nothing, so nobody sleeps, but while s_sleepForGood is on: then a Wait lasts until
// a Set, however short its time limit, and a wake-up that is missing shows. One signal is enough:
// only the GX thread's event is waited on then)
static std::atomic<bool> s_sleepForGood{ false }, s_signal{ false };
static std::atomic<int> s_asleep{ 0 };
void PlatformEvent::Set()
{
    if (!gxstats::t_gx) s_signal = true;   // (the GX thread's own Sets are for the game's thread)
}
void PlatformEvent::Wait(uint32_t)
{
    if (!s_sleepForGood.load() || !gxstats::t_gx) return;
    s_asleep++;
    while (s_sleepForGood.load() && !s_signal.exchange(false)) std::this_thread::sleep_for(std::chrono::microseconds(200));
    s_asleep--;
}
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
void FrameShown() {}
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
// Another FIFO for the CPU and the GP, with its pointers as they were saved (GXSetCPUFifo, GXSetGPFifo);
// bp: the breakpoint's address, written before the GP reads on (0: left as it is)
static void SwitchFifo(uint32_t base, uint32_t size, uint32_t rptr, uint32_t wptr, uint32_t bp = 0)
{
    s_base = base;
    s_end = base + size - 4;
    s_piBase = base;
    s_piEnd = s_end & 0x1FFFFFE0;
    s_piWptr = wptr;
    Control(s_enable & ~0x1);
    Register32(0x20, base);
    Register32(0x24, s_end);
    Register32(0x30, wptr - rptr);
    Register32(0x34, wptr);
    Register32(0x38, rptr);
    Control(s_enable | 0x10);
    if (bp) Register32(0x3C, bp);
    Control(s_enable | 0x1);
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
// Where in the stream the GP stands: the commands it has run (each is one byte here)
static int64_t GpAt() { return s_fifoAppended - (int64_t)(s_unparsedBytes.size() - s_parseOffset); }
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

// Call of Duty 2's frame loop in a level: the GP is held at a frame's end while the CPU writes the next
// one, then moved on by moving the breakpoint, never by turning it off: to the new frame's first
// marker, and from there to its last. With more than half the FIFO between the first marker and the write
// pointer the breakpoint was taken for one ahead of the write pointer, a lap later: the GP ran through the
// frame's markers, the game waited a second for each and started graphics again (3 fps)
// inList: the breakpoint moves (from an interrupt) while the CPU records a display list
static void FramesHandedOverByMovingTheBreakPoint(uint32_t frame, bool inList = false)
{
    const auto list = [&](bool on) {   // (GXBeginDisplayList, GXEndDisplayList: the CPU's FIFO alone)
        static uint32_t wptr = 0;
        if (!inList) return;
        if (on) wptr = s_piWptr;
        s_piBase = on ? 0x00900000 : s_base;
        s_piEnd = on ? 0x0090FFE0 : s_end & 0x1FFFFFE0;
        s_piWptr = on ? 0x00900000 : wptr;
        Control(on ? s_enable & ~0x10 : s_enable | 0x10);
        if (on) Put(0x40);
    };
    const uint32_t base = 0x00A00000, size = 0x63C00;   // (its FIFO's size)
    s_enable = 0;
    GX_ResetFifo();   // (the level's start: GXAbortFrame, nothing let go since)
    SetFifo(base, size, base);
    Put(0x1000);
    EnableBreakPt(ReadWritePointer());
    CHECK(BreakPointHit());
    BreakPointInterrupt();
    for (int i = 0; i < 12; i++)   // (several times round the FIFO)
    {
        if (i % 3 == 1) Put(22);   // (part of a burst: the write pointer trails it)
        Put(0x40);
        const uint32_t first = ReadWritePointer();
        const int64_t firstAt = s_streamW.load() - s_burstBytesCollected;
        Put(frame - 0x80);
        const uint32_t last = ReadWritePointer();
        const int64_t lastAt = s_streamW.load() - s_burstBytesCollected;
        Put(0x40);
        list(true);
        EnableBreakPt(first);
        // (the status says read idle while a list is recorded: HeldDistance)
        CHECK(BreakPointHit() && s_cpInterrupt && (inList || !ReadIdle()));
        CHECK(s_gpStopAt.load() == firstAt && GpAt() == firstAt);
        BreakPointInterrupt();
        EnableBreakPt(last);
        CHECK(BreakPointHit() && s_cpInterrupt && (inList || !ReadIdle()));
        CHECK(s_gpStopAt.load() == lastAt && GpAt() == lastAt);
        BreakPointInterrupt();
        list(false);
    }
    // and one ahead of the write pointer is still ahead of it, with the GP held or on its way there
    const uint32_t ahead = base + (s_piWptr + 0x400 - base) % size;
    for (int again = 0; again < 2; again++)
    {
        EnableBreakPt(ahead);
        CHECK(!BreakPointHit() && ReadIdle());
    }
    CHECK(GpAt() == s_streamW.load());
    Put(0x400);
    CHECK(BreakPointHit());
    DisableBreakPt();
    CHECK(ReadIdle());
}

constexpr uint32_t kList = 0x00900000;   // a display list's buffer
// The CPU's pipe to a display list and back, the GP's FIFO as it is
static void RecordList(bool on)
{
    static uint32_t wptr = 0;
    if (on) wptr = s_piWptr;
    s_piBase = on ? kList : s_base;
    s_piEnd = on ? kList + 0xFFE0 : s_end & 0x1FFFFFE0;
    s_piWptr = on ? kList : wptr;
    Control(on ? s_enable & ~0x10 : s_enable | 0x10);
    if (on) Put(0x40);
}

// The GP held in one FIFO, and the game goes on in another it had used before, the breakpoint moved to
// an address there, a little ahead of its write pointer: the stop in the first FIFO is in the stream
// before that place, but says nothing about it
static void StopInAnotherFifo()
{
    const uint32_t a = 0x00A00000, b = 0x00C80000, size = 0x10000;
    s_enable = 0;
    GX_ResetFifo();
    SetFifo(b, size, b);
    Put(0x3000);
    const uint32_t saved = ReadWritePointer();
    SetFifo(a, 0x63C00, a);
    Put(0x100);
    EnableBreakPt(ReadWritePointer());
    CHECK(BreakPointHit());
    BreakPointInterrupt();
    Put(0x20000);
    SwitchFifo(b, size, saved - 0x20, saved, saved + 0x400);
    CHECK(!BreakPointHit() && GpAt() == s_streamW.load());
    const int64_t at = s_streamW.load() + 0x400;
    Put(0x1000);
    CHECK(BreakPointHit() && s_gpStopAt.load() == at && GpAt() == at);
    DisableBreakPt();
    CHECK(GpAt() == s_streamW.load());
}

// FIFOs the CPU fills in RAM and hands over (never linked: Pokemon XD). The GP is held in one, and the
// game hands the same one over again with the read pointer further on, past the breakpoint it left on:
// the GP goes on from there and comes to that address a lap later
static void HandedOverPastTheStop()
{
    const uint32_t base = 0x00D00000, size = 0x10000;
    s_enable = 0;
    GX_ResetFifo();
    const auto fill = [&](uint32_t from, uint32_t bytes) {   // (the CPU alone in it)
        s_piBase = base;
        s_piEnd = base + size - 0x20;
        s_piWptr = base + from;
        Control(s_enable & ~0x10);
        Put(bytes);
        s_piBase = kList;   // (and off to another one)
        s_piEnd = kList + 0xFFE0;
        s_piWptr = kList;
    };
    const auto handOver = [&](uint32_t rptr, uint32_t wptr) {
        Control(s_enable & ~0x1);
        Register32(0x20, base);
        Register32(0x24, base + size - 4);
        Register32(0x34, base + wptr);
        Register32(0x38, base + rptr);
        Control(s_enable | 0x1);
    };
    Register32(0x20, base);   // (the GP has it, and reads nothing yet)
    fill(0, 0xF000);
    handOver(0, 0xF000);
    const int64_t start = s_streamW.load() - 0xF000;
    EnableBreakPt(base + 0x8000);
    CHECK(BreakPointHit() && s_gpStopAt.load() == start + 0x8000);
    BreakPointInterrupt();
    fill(0xF000, 0x1400);
    handOver(0xF000, 0x400);
    CHECK(s_streamW.load() == start + 0x10400);
    CHECK(!BreakPointHit() && s_gpStopAt.load() == start + 0x18000);
    DisableBreakPt();
}

// Let go once, then most of a lap written, and the breakpoint armed a little ahead of the write pointer (also
// from an interrupt that came while a display list is recorded): a lap has passed since the GP was
// let go, so that address is still ahead
static void AheadLongAfterLetGo(bool inList)
{
    const uint32_t base = 0x00A00000, size = 0x63C00;
    s_enable = 0;
    GX_ResetFifo();
    SetFifo(base, size, base);
    Put(0x1000);
    EnableBreakPt(ReadWritePointer());
    BreakPointInterrupt();
    DisableBreakPt();
    Put(inList ? size : size - 0x200);
    const uint32_t ahead = s_piWptr + 0x400;
    const int64_t at = s_streamW.load() + 0x400;
    if (inList) RecordList(true);
    EnableBreakPt(ahead);
    CHECK(!BreakPointHit() && s_gpStopAt.load() == at && GpAt() == s_streamW.load());
    if (inList) RecordList(false);
    Put(0x1000);
    CHECK(BreakPointHit() && GpAt() == at);
    DisableBreakPt();
}

// Rogue Squadron II's way: the GP held at a frame's end, let go when over half the FIFO is written after it,
// and the breakpoint armed at the next frame's end right away. The GP can't be past that yet, so it
// stops there in this lap (the GP of this test runs on the moment it is let go: only its stop is looked at)
static void LetGoAndArmedAtOnce()
{
    s_enable = 0;
    GX_ResetFifo();
    SetFifo(0x00A00000, 0x10000, 0x00A00000);
    Put(0x1000);
    EnableBreakPt(ReadWritePointer());
    CHECK(BreakPointHit());
    for (int i = 0; i < 12; i++)
    {
        BreakPointInterrupt();
        Put(0x40);
        const uint32_t end = ReadWritePointer();
        const int64_t endAt = s_streamW.load();
        Put(0x9000);
        DisableBreakPt();
        EnableBreakPt(end);
        CHECK(BreakPointHit() && s_gpStopAt.load() == endAt);
    }
    DisableBreakPt();
}

// The read pointer put back before the breakpoint the GP was let go from: hit again at once. That stop
// is in this FIFO too, although the last one armed was in another: moved on from there, while a list is
// recorded, to a marker with over half the FIFO written after it
static void ReadAgainThenMovedOn()
{
    const uint32_t a = 0x00A00000, size = 0x63C00;
    s_enable = 0;
    GX_ResetFifo();
    SetFifo(a, size, a);
    Put(0x4000);
    const uint32_t end = ReadWritePointer();
    EnableBreakPt(end);
    CHECK(BreakPointHit());
    DisableBreakPt();
    SetFifo(0x00C80000, 0x10000, 0x00C80000);
    EnableBreakPt(0x00C80800);   // (ahead, never reached)
    CHECK(!BreakPointHit());
    Control(s_enable & ~0x1);
    Control(s_enable & ~0x22);
    SwitchFifo(a, size, end - 0x40, end);   // (and back; that stop is outside this one)
    CHECK(s_gpStopAt.load() == -1);
    Register32(0x3C, end);
    Register32(0x38, end - 0x40);
    Control(s_enable | 0x22);   // (armed once: GP reads were on)
    CHECK(BreakPointHit());
    BreakPointInterrupt();
    Put(0x40);
    const uint32_t first = ReadWritePointer();
    const int64_t firstAt = s_streamW.load();
    Put(0x40000);
    RecordList(true);
    EnableBreakPt(first);
    CHECK(BreakPointHit() && s_gpStopAt.load() == firstAt && GpAt() == firstAt);
    RecordList(false);
    DisableBreakPt();
}

// The GP held with `filled` bytes written after it, and the breakpoint moved to an address `back`
// before the one it stands at: it has read that, and gets there only when the CPU has written up to it
// a lap later
static void MovedBack(uint32_t filled, uint32_t back)
{
    const uint32_t base = 0x00A00000, size = 0x63C00;
    s_enable = 0;
    GX_ResetFifo();
    SetFifo(base, size, base);
    Put(0x4000);
    const uint32_t held = ReadWritePointer();
    const int64_t heldAt = s_streamW.load();
    EnableBreakPt(held);
    CHECK(BreakPointHit() && GpAt() == heldAt);
    BreakPointInterrupt();
    Put(filled);
    CHECK(GpAt() == heldAt);
    EnableBreakPt(held - back);
    CHECK(!BreakPointHit() && ReadIdle() && GpAt() == s_streamW.load());
    Put(size - filled - back + 0x40);
    CHECK(BreakPointHit() && GpAt() == heldAt + size - back);
    DisableBreakPt();
    CHECK(ReadIdle() && GpAt() == s_streamW.load());
}

// ---------------------------------------------------------------- with the GX thread (last)
// Waits for something another thread does; false when it hasn't after a minute. Threads that wait
// for each other are the fault these tests look for, so the wait must end; however busy the
// computer is, a thread gets its turn long before
template <class F>
static bool Within(F&& happened)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::minutes(1);
    while (!happened())
    {
        if (std::chrono::steady_clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return true;
}

// OpenGL from now on. (The program never changes renderer while it runs; here the GX thread may be
// in the middle of an idle round begun with the other one, so two of its rounds are waited for)
static bool SwitchToOpenGL()
{
    s_openGL = true;
    const int before = s_gxThreadDone.load();
    return Within([&] { return s_gxThreadDone.load() >= before + 2; });
}

// a renderer that counts the calls it gets, and the wrong ones
static std::atomic<int> s_callsRun{ 0 }, s_callsWrong{ 0 };
static GfxTexture* const s_madeUpTexture = reinterpret_cast<GfxTexture*>(0x12345670);
static GfxBackend RecordingRenderer()
{
    GfxBackend b{};
    b.id = "d3d11";
    b.name = "made up";
    b.init = [] { return true; };
    b.clearColor = [](GfxTexture* t, const float* c) {
        if (t != s_madeUpTexture || c[0] != 0.25f || c[3] != 1.0f) s_callsWrong++;
        s_callsRun++;
    };
    return b;
}

// The game's thread holds the GP's lock while it records graphics calls (Render_PresentVIXFB,
// Render_PresentRamXFB); the GX thread, idle meanwhile, must not hand them over half written
static void TestIdleHandOver()
{
    static const GfxBackend renderer = RecordingRenderer();
    s_gfx = &renderer;
    CHECK(Gfx_Init());
    CHECK(RecorderOn());   // (else the GX thread takes no lock before it hands calls over)
    g_gpuThread = true;
    GX_StartThread();
    CHECK(s_renderThreadLaunched);
    const float color[4] = { 0.25f, 0, 0, 1.0f };
    int recorded = 0, early = 0;
    for (int i = 0; i < 50; i++)
    {
        auto lk = GX_SyncGPU();
        Gfx_ClearColor(s_madeUpTexture, color);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (s_callsRun.load() != recorded) early++;   // (nobody but this thread may hand it over)
        Gfx_ClearColor(s_madeUpTexture, color);
        recorded += 2;
        Gfx_ThreadDone(false);
        if (!Within([&] { return s_callsRun.load() == recorded; })) break;
    }
    CHECK(early == 0);
    CHECK(s_callsRun.load() == 100 && s_callsWrong.load() == 0);
    // what the GX thread itself left recorded goes out when it is idle (here recorded for it,
    // under the lock, and not handed over)
    {
        auto lk = GX_SyncGPU();
        Gfx_ClearColor(s_madeUpTexture, color);
    }
    CHECK(Within([] { return s_callsRun.load() == 101; }));
}

// OpenGL: the GX thread has the context from its last draw, a breakpoint lets the GP read on, and
// the game's thread shows a picture before the GX thread looked: it holds the GP's lock and waits
// for the context, while the GX thread wants the lock
static void TestContextWhileWaitingForTheGp()
{
    CHECK(SwitchToOpenGL());
    {
        auto lk = GX_SyncGPU();
        GX_KickGPU();
        CHECK(Within([] { return !s_gpKick.load(); }));   // (the GX thread saw it, and wants the lock)
        s_contextAsked = false;                           // (whatever its idle code did before that)
        s_context = Context::GxThread;
        s_contextWanted = true;   // (Acquire)
        const bool got = Within([] { return s_context.load() == Context::Nobody; });
        CHECK(got);
        s_context = Context::GameThread;
        Gfx_ThreadDone(false);
        CHECK(s_context.load() == Context::Nobody);
    }
    // and it goes on afterwards
    const int before = s_gxThreadDone.load();
    CHECK(Within([&] { return s_gxThreadDone.load() > before; }));
    s_openGL = false;
}

// OpenGL: the GX thread sleeps, nothing to do, with the context from its last draw, and the game's
// thread shows a picture. It must be woken for it, or every picture waits until its sleep runs out
static void TestSleepingWithTheContext()
{
    CHECK(SwitchToOpenGL());
    s_context = Context::Nobody;
    s_contextWanted = false;
    s_signal = false;
    s_sleepForGood = true;
    CHECK(Within([] { return s_asleep.load() == 1; }));
    s_context = Context::GxThread;
    // (as if it was just falling asleep, its flag not up yet: handing commands over doesn't wake it)
    s_renderThreadDozing = false;
    std::atomic<bool> got{ false }, freeThen{ false };
    std::thread game([&] {
        auto lk = GX_SyncGPUFor(GameWait::GfxXfb);
        freeThen = s_context.load() == Context::Nobody;   // (Acquire has nothing to wait for)
        got = true;
    });
    CHECK(Within([&] { return got.load(); }));
    if (!got.load()) s_sleepForGood = false;   // (it wakes by itself, so the test ends)
    game.join();
    CHECK(freeThen.load());
    // a read of the GP's status needs no context and doesn't wake it for one
    s_contextWanted = false;
    s_context = Context::GxThread;
    GX_SyncGPUFor(GameWait::GfxStatus);
    CHECK(!s_contextAsked.load() && s_context.load() == Context::GxThread);
    s_sleepForGood = false;
    s_openGL = false;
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
    for (uint32_t frame : { 0x8000u, 0x31000u, 0x32000u, 0x48000u, 0x60000u }) FramesHandedOverByMovingTheBreakPoint(frame);
    for (uint32_t frame : { 0x8000u, 0x31000u, 0x32000u, 0x48000u, 0x60000u }) FramesHandedOverByMovingTheBreakPoint(frame, true);
    for (uint32_t filled : { 0x32000u, 0x48000u, 0x60000u })
        for (uint32_t back : { 0x20u, 0x40u, 0x1000u }) MovedBack(filled, back);
    StopInAnotherFifo();
    HandedOverPastTheStop();
    AheadLongAfterLetGo(true);
    AheadLongAfterLetGo(false);
    LetGoAndArmedAtOnce();
    ReadAgainThenMovedOn();
    TestIdleHandOver();
    // (each needs the GX thread the one before left working: a broken one could hold this one up)
    if (!g_fails) TestContextWhileWaitingForTheGp();
    if (!g_fails) TestSleepingWithTheContext();
    printf("gx fifo: %d checks, %d failed\n", g_checks, g_fails);
    fflush(stdout);
    std::_Exit(g_fails ? 1 : 0);   // (the GX thread still runs: no destructors under it)
}
