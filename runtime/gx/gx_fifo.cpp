// SPDX-License-Identifier: GPL-2.0-or-later
// GX_ComputeLayout follows Dolphin's VertexLoaderBase::GetVertexSize and the vertex loaders'
// GetSize tables (Copyright 2008-2014 Dolphin Emulator Project, GPL-2.0-or-later; commit 44f6a70).
// RunCommands is ported from Dolphin's OpcodeDecoding.h / .cpp (Copyright 2008 Dolphin Emulator
// Project, GPL-2.0-or-later; commit 44f6a70): see the note above it for what was changed.
#include "gx_state.h"
#include "gx_stats.h"
#include "fifo_record.h"
#include "gfx.h"
#include "../hw/hw.h"
#include "../kernel/memory.h"
#include "../log.h"
#include "../native_report.h"
#include "../platform/platform.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <concepts>
#include <deque>
#include <format>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <cstdlib>
#include <vector>

GXState g_gx;

// The PI's CPU FIFO registers (hw/mmio.cpp)
uint32_t PI_GetFifoBase();
uint32_t PI_GetFifoEnd();
uint32_t PI_GetFifoWptr();
void PI_SetFifoWptr(uint32_t v);

// formats 5-7 aren't defined; the hardware reads them as floats (Dolphin's InvalidFloat5-7),
// so they take 4 bytes each: 0 made a draw shorter than the game wrote it and the command
// stream went out of step after it
static const uint8_t kVertexComponentBytes[8] = { 1, 1, 2, 2, 4, 4, 4, 4 };
static const uint8_t kVertexColorBytes[8] = { 2, 3, 4, 2, 3, 4, 0, 0 };

// The vertex format of VAT slot vat with the current vertex descriptor, and the size of one
// vertex in the command stream (Dolphin: VertexLoaderBase::GetVertexSize with the GetSize
// tables of VertexLoader_Position / _Normal / _Color / _TextCoord.h; fields from CPMemory.h's
// TVtxDesc and UVAT_group0-2). Counts are stored as numbers of components: posCnt 2 or 3,
// nrmCnt 1 (N) or 3 (NBT), texCnt 1 or 2; colCnt is the VAT's RGB / RGBA bit (unused: the
// colour format alone decides what is read, as in Dolphin).
void GX_ComputeLayout(int vat, VertexLayout& l)
{
    const uint32_t lo = g_gx.cp[CP_VCD_LO], hi = g_gx.cp[CP_VCD_HI];
    const uint32_t g0 = g_gx.cp[CP_VAT_A + vat], g1 = g_gx.cp[CP_VAT_B + vat], g2 = g_gx.cp[CP_VAT_C + vat];
    l = {};

    // TVtxDesc low: PosMatIdx bit 0, Tex0-7MatIdx bits 1-8, Position 9-10, Normal 11-12,
    // Color0 13-14, Color1 15-16; high: TexCoord i at bits 2i (NotPresent / Direct / Index8 / Index16)
    l.posMtxIdx = lo & 1;
    for (int i = 0; i < 8; i++) l.texMtxIdx[i] = (lo >> (1 + i)) & 1;
    l.pos = (lo >> 9) & 3;
    l.nrm = (lo >> 11) & 3;
    l.col[0] = (lo >> 13) & 3;
    l.col[1] = (lo >> 15) & 3;
    for (int i = 0; i < 8; i++) l.tex[i] = (hi >> (2 * i)) & 3;

    // UVAT_group0: PosElements bit 0, PosFormat 1-3, PosFrac 4-8, NormalElements 9,
    // NormalFormat 10-12, Color0Elements 13, Color0Comp 14-16, Color1Elements 17,
    // Color1Comp 18-20, Tex0 elements 21 / format 22-24 / frac 25-29, ByteDequant 30,
    // NormalIndex3 31
    l.posCnt = (g0 & 1) ? 3 : 2;
    l.posFmt = (g0 >> 1) & 7;
    l.posShift = (g0 >> 4) & 0x1F;
    l.nrmCnt = ((g0 >> 9) & 1) ? 3 : 1;
    l.nrmFmt = (g0 >> 10) & 7;
    l.colCnt[0] = (g0 >> 13) & 1;
    l.colFmt[0] = (g0 >> 14) & 7;
    l.colCnt[1] = (g0 >> 17) & 1;
    l.colFmt[1] = (g0 >> 18) & 7;
    l.byteDequant = (g0 >> 30) & 1;
    l.nrmIndex3 = (g0 >> 31) & 1;
    // texture coordinates: elements bit, 3 format bits, 5 frac bits each (VAT::GetTexFormat,
    // GetTexElements, GetTexFrac); Tex4's frac is the first field of group 2
    auto tex = [&](int i, uint32_t g, int bit, uint32_t frac) {
        l.texCnt[i] = ((g >> bit) & 1) ? 2 : 1;
        l.texFmt[i] = (g >> (bit + 1)) & 7;
        l.texShift[i] = frac & 0x1F;
    };
    tex(0, g0, 21, g0 >> 25);
    tex(1, g1, 0, g1 >> 4);
    tex(2, g1, 9, g1 >> 13);
    tex(3, g1, 18, g1 >> 22);
    tex(4, g1, 27, g2);
    tex(5, g2, 5, g2 >> 9);
    tex(6, g2, 14, g2 >> 18);
    tex(7, g2, 23, g2 >> 27);

    // GetVertexSize: one byte for each matrix index, then each attribute: its data when
    // direct, else its index (1 or 2 bytes; three of them for NBT normals with NormalIndex3)
    auto indexSize = [](uint8_t type) -> uint32_t { return type == 2 ? 1 : 2; };
    uint32_t size = (uint32_t)std::popcount(lo & 0x1FFu);
    if (l.pos == 1) size += kVertexComponentBytes[l.posFmt] * l.posCnt;
    else if (l.pos) size += indexSize(l.pos);
    if (l.nrm == 1) size += kVertexComponentBytes[l.nrmFmt] * 3 * l.nrmCnt;
    else if (l.nrm) size += indexSize(l.nrm) * (l.nrmCnt == 3 && l.nrmIndex3 ? 3 : 1);
    for (int i = 0; i < 2; i++)
    {
        if (l.colFmt[i] > 5) continue;   // undefined colour formats take 0 bytes (Dolphin's GetSize)
        if (l.col[i] == 1) size += kVertexColorBytes[l.colFmt[i]];
        else if (l.col[i]) size += indexSize(l.col[i]);
    }
    for (int i = 0; i < 8; i++)
    {
        if (l.tex[i] == 1) size += kVertexComponentBytes[l.texFmt[i]] * l.texCnt[i];
        else if (l.tex[i]) size += indexSize(l.tex[i]);
    }
    l.size = size;
}

// ------------------------------------------------------------------ PE (pixel engine) registers
// Register file, the token and the two PE interrupts. The GX thread raises the interrupts
// (token and draw-done commands), the CPU thread acknowledges them: one lock for all of it.
static uint16_t s_pixelEngineRegisters[64];
static uint16_t s_lastStreamToken = 0;          // last token the command stream set
static bool s_tokenInterruptPending = false;       // token interrupt pending
static bool s_drawDoneInterruptPending = false;      // draw-done interrupt pending
static uint16_t s_pixelEngineInterruptEnables = 0;        // bit 0: token interrupt on, bit 1: draw-done interrupt on
// guards all of the above; a thread already holding it may take it again
using PixelEngineLock = std::recursive_mutex;
static PixelEngineLock s_pixelEngineLock;
// draw-done (finish) interrupts raised and acknowledged, for GX_DebugState
static std::atomic<uint64_t> s_peFinishCount{ 0 }, s_peFinishAcks{ 0 };

// Each PI line is up while its interrupt is pending and enabled
static void PE_UpdateInterrupts()
{
    std::lock_guard lk(s_pixelEngineLock);
    PI_SetInterrupt(INT_CAUSE_PE_TOKEN, s_tokenInterruptPending && (s_pixelEngineInterruptEnables & 1));
    PI_SetInterrupt(INT_CAUSE_PE_FINISH, s_drawDoneInterruptPending && (s_pixelEngineInterruptEnables & 2));
}

uint16_t PE_Read16(uint32_t off)
{
    GX_PipeTake();   // (what the game has staged comes before this, as it wrote it: hw/mmio.cpp)
    switch (off)
    {
    case 0x0A:   // interrupt control
    {
        // Bits 2 and 3 (token / draw-done interrupt) only acknowledge when written and read
        // as 0 (Dolphin does the same). Handlers update this register by read-modify-write:
        // Brawl's SDK reads it, sets its own bit and writes it back. Read back as set, a
        // pending draw-done went out with the token handler's write and was acknowledged
        // unseen, and the game waited for it forever (in GXDrawDone).
        return s_pixelEngineInterruptEnables & 3;
    }
    case 0x0E:   // token
        return s_lastStreamToken;
    case 0x10: case 0x12: case 0x14: case 0x16:   // bounding box left/right/top/bottom
    {
        extern uint16_t Render_ReadBBox(uint32_t peOffset);
        return Render_ReadBBox(off);
    }
    default:
        if (off >= 0x18 && off < 0x30)   // performance counters (gx/renderer.cpp)
        {
            extern uint16_t Render_ReadPerfCounter(uint32_t peOffset);
            return Render_ReadPerfCounter(off);
        }
        return s_pixelEngineRegisters[(off >> 1) & 63];
    }
}

void PE_Write16(uint32_t off, uint16_t v)
{
    GX_PipeTake();
    switch (off)
    {
    case 0x0A:   // interrupt control: enables, and acknowledges in bits 2 (token) and 3 (draw-done)
    {
        std::lock_guard lk(s_pixelEngineLock);
        s_pixelEngineInterruptEnables = v & 3;
        if (v & 4) s_tokenInterruptPending = false;
        if (v & 8)
        {
            s_drawDoneInterruptPending = false;
            s_peFinishAcks++;
        }
        PE_UpdateInterrupts();
        break;
    }
    case 0x0E:
    {
        std::lock_guard lk(s_pixelEngineLock);
        s_lastStreamToken = v;
        break;
    }
    default:
        s_pixelEngineRegisters[(off >> 1) & 63] = v;
        break;
    }
}

// ------------------------------------------------------------------ CP (command processor) registers
// 16-bit register file (entry 1: control, entry 3: performance select) and the GP FIFO's
// 32-bit registers as the game set them
static uint16_t s_commandProcessorRegisters[64];
static uint32_t s_cmdFifoStartAddress = 0, s_cmdFifoEndAddress = 0;
static uint32_t s_cmdFifoHighMark = 0, s_cmdFifoLowMark = 0;    // high / low watermark
static uint32_t s_cmdFifoGameSpan = 0;                // read/write distance as written
static uint32_t s_cmdFifoWritePosition = 0, s_cmdFifoReadPosition = 0;
static uint32_t s_cmdFifoBreakAddress = 0;                 // breakpoint address

std::unique_lock<std::mutex> GX_SyncGPU();   // (the GX thread section)
std::unique_lock<std::mutex> GX_SyncGPUFor(GameWait why);   // (the same; the game thread's wait counted as `why`)

// ---- FIFO breakpoint (CP control bit 1 = breakpoint on, bit 5 = its interrupt on; status
// bit 4 = hit). The GP stops at the FIFO address in 0x3C/0x3E and raises the CP interrupt.
// Games that render ahead hand frames over with it (GXEnableBreakPt at the end of a frame's
// commands, GXSetBreakPtCallback): Batman: Dark Tomorrow's renderer waited for its callback
// forever while it was never raised. Our GP doesn't read the FIFO from RAM, so the break
// address is turned into a position in the gather-pipe byte stream when it is armed, and
// the GPU thread checks that position as it executes commands.
static std::atomic<int64_t> s_streamW{ 0 };       // CPU: bytes sent to the GP (not display lists)
// GPU: bytes read from the FIFO (executed, or the start of a command still waiting for the
// rest of its bytes: the hardware's breakpoint is on the read address, not on commands, and a
// frame-end breakpoint can land in the middle of one whose end is still in the gather pipe)
static std::atomic<int64_t> s_streamDone{ 0 };
static int s_breakLogs = 0;                       // first few arm/hit lines go to the log
// RECOMP_GX_BREAK_LOG=<n>: that many breakpoint lines instead of 6 (debugging a game's frame sync)
static const int s_breakLogMax = [] { const char* e = getenv("RECOMP_GX_BREAK_LOG"); return e ? atoi(e) : 6; }();
static std::atomic<int64_t> s_breakAt{ -1 };      // stream position of the breakpoint, -1 = off
static std::atomic<bool> s_breakHit{ false };
// Where the GP stops reading: the breakpoint's position from the moment it is armed until the
// game turns it off or moves it (-1 = no stop). The hardware stops at the breakpoint, and
// games depend on it: Dark Tomorrow's pre-retrace callback shows a frame only when the PE
// token is exactly one more than the last one shown, and a GP that ran on into the next
// frame's token made that never true again.
static std::atomic<int64_t> s_gpStopAt{ -1 };
static uint32_t s_gpStopBase = 0;   // the FIFO that stop is in (its base; CPU thread)
static int64_t s_releasedAt = -1;   // where the GP last stopped, once let go (CPU thread)
static int64_t s_releasedMax = -1;  // the furthest such point so far (CP_ArmBreakpoint)
static int64_t s_releasedWptr = 0;  // the CPU's position in the stream when the GP was last let go
// Where in the stream the CPU's write pointer was when the game last gave the GP its FIFO
// empty (the read pointer set equal to the write pointer: GXInit, GXSetGPFifo of a fresh
// FIFO), -1 if never: the hardware GP's read pointer starts there, so it can't stop at any
// point before it (CP_ArmBreakpoint)
static int64_t s_gpFreshFloor = -1;
static uint32_t s_gpFreshBase = 0, s_gpFreshWptr = 0;   // the FIFO that was set empty there (its base, its write pointer)
static bool s_cpRptrSet = false;    // the game wrote the GP's read pointer since the last arm
static bool s_cpRptrWritten = false;   // ... since the GP was last handed a FIFO (FeedGPFifo)
static void GX_KickGPU();   // the GP may read on: process what it holds (GPU thread section)
static bool FeedGPFifo();   // the GP's FIFO is one the CPU filled in RAM: hand its commands over (true if any)
static std::recursive_mutex s_breakMutex;
static uint32_t s_burstBytesCollected = 0;                // bytes in the current 32-byte burst

// The last FIFO breakpoint events, for the hang watchdog's report (GX_DebugState): kept in
// memory, so a game's frame sync can be seen where it stopped without RECOMP_GX_BREAK_LOG,
// whose thousands of log lines change the timing enough that a hang seldom happens with it
// (Call of Duty 2's front end). kind: 'C' control write (a: old, b: new), 'A' armed (a:
// address, b: what was decided: 'S' stop there, 'L' left already / outside, 'O' from before the
// last FIFO reset, 'R' read again),
// 'H' hit, 'F' the GP's FIFO set empty, 'X' FIFO reset (a: bytes dropped); pos: the stream
// position it is about (the stop, or the write pointer), sent / read: the stream then.
struct BreakEvent { char kind; uint32_t a, b; int64_t pos, sent, read; };
static BreakEvent s_breakEvents[32];
static unsigned s_breakEventCount = 0;
static void BreakEventAdd(char kind, uint32_t a, uint32_t b, int64_t pos)
{
    std::lock_guard lk(s_breakMutex);   // (the GPU thread adds hits)
    s_breakEvents[s_breakEventCount++ % std::size(s_breakEvents)] =
        { kind, a, b, pos, s_streamW.load() - (int64_t)s_burstBytesCollected, s_streamDone.load() };
}
// Bytes the GP was sent that never reached the FIFO in RAM: the start of a burst still in the
// gather pipe when the CPU redirected it (GXRedirectWriteGatherPipe, a display list). Ours
// sends bytes on as they come; the hardware's pipe holds them until 32 are there, and then
// they go where the pipe points by then (the redirect's buffer: GXRedirectWriteGatherPipe's
// GXFlush pads with 32 zero bytes, so what is left over after the burst to the FIFO goes
// there). Each entry: where in the stream such bytes end, and how many. CP_ArmBreakpoint
// leaves them out when it turns a distance in the FIFO into one in the stream.
struct OrphanBytes { int64_t end; int64_t n; };
static std::deque<OrphanBytes> s_orphans;
// The stream position `distance` FIFO bytes after the position `from`: further on by the bytes
// orphaned in between
static int64_t StreamPosAfter(int64_t from, int64_t distance)
{
    int64_t at = from + distance;
    for (const OrphanBytes& o : s_orphans)
        if (o.end > from && o.end - o.n < at) at += o.n;
    return at;
}

// The write pointers the game has read (PI 0x14: GXGetFifoPtrs, GXSaveCPUFifo), newest last, and
// how many it had read at the last FIFO reset. A game's breakpoint addresses are such values, so
// they tell an address from before the reset from one after it (CP_ArmBreakpoint).
static uint32_t s_wptrReads[256];
static uint64_t s_wptrReadCount = 0, s_wptrReadsAtReset = 0;
void GX_NoteWptrRead(uint32_t wptr)   // (hw/mmio.cpp PI_Read32, the game's thread)
{
    wptr &= 0x1FFFFFE0;
    if (s_wptrReadCount && s_wptrReads[(s_wptrReadCount - 1) % std::size(s_wptrReads)] == wptr &&
        s_wptrReadCount != s_wptrReadsAtReset) return;   // (the same again: a game polling it)
    s_wptrReads[s_wptrReadCount++ % std::size(s_wptrReads)] = wptr;
}
// Whether the game read this address before the last FIFO reset and not since
static bool FromBeforeReset(uint32_t address)
{
    if (!s_wptrReadsAtReset) return false;   // (no reset, or nothing read before it)
    const uint64_t kept = std::min<uint64_t>(s_wptrReadCount, std::size(s_wptrReads));
    bool before = false;
    for (uint64_t i = s_wptrReadCount - kept; i < s_wptrReadCount; i++)
    {
        if (s_wptrReads[i % std::size(s_wptrReads)] != address) continue;
        if (i >= s_wptrReadsAtReset) return false;
        before = true;
    }
    return before;
}
static inline bool RecordingToRAM();              // the CPU's FIFO isn't the GP's (below)
static bool GPFifoPending(uint32_t base);         // a FIFO the CPU filled, not handed to the GP yet
// Where each FIFO's write pointer is in the GP's command stream, by its base address: set as
// the CPU writes to the GP's FIFO (Gather) and when a FIFO the CPU filled in RAM is handed to
// the GP (FeedGPFifo). A game that keeps two FIFOs fills one while the GP reads the other, and
// puts a breakpoint in the GP's (Pokemon XD at the end of a frame, then swaps them from its
// breakpoint callback): the breakpoint's stream position is worked out from the GP's FIFO
// then, not from the CPU's, which is somewhere else in RAM. (All on the CPU thread.)
// (linked: the CPU wrote it straight to the GP, so its commands went to the GP only and RAM
// never had them: FeedGPFifo must not hand them over from RAM again)
struct FifoStreamPos { uint32_t wptr; int64_t pos; bool linked = false; };
static std::unordered_map<uint32_t, FifoStreamPos> s_fifoStreamPos;
static uint32_t s_attachedBase = 0;      // the FIFO the CPU last wrote straight to the GP
static FifoStreamPos s_attachedPos{};    // its entry, kept here (updated every burst)
static const FifoStreamPos* FifoStreamPosOf(uint32_t base)
{
    if (base && base == s_attachedBase) return &s_attachedPos;
    auto it = s_fifoStreamPos.find(base);
    return it == s_fifoStreamPos.end() ? nullptr : &it->second;
}

// How far the hardware GP would be behind the CPU: the bytes written past the breakpoint it
// is held at (0 when it isn't held: ours reads everything as it comes). Only when the GP
// reads the FIFO the CPU writes, where the stop is a position in the CPU's stream (a FIFO
// handed over from RAM, Pokemon XD's, has positions of its own).
static int64_t HeldDistance()
{
    int64_t stop = s_gpStopAt.load();
    if (!s_breakHit.load() || stop < 0 || !(s_commandProcessorRegisters[1] & 2)) return 0;
    if ((s_cmdFifoStartAddress & 0x1FFFFFE0) != (PI_GetFifoBase() & 0x1FFFFFE0) || RecordingToRAM()) return 0;
    return std::max<int64_t>(0, s_streamW.load() - (int64_t)s_burstBytesCollected - stop);
}

// The FIFO's fill against its watermarks (CP status bits 0 and 1). On the hardware a CPU
// that writes while the GP is held fills the FIFO: over the high watermark, the CP's
// overflow interrupt (control bit 2) has the SDK suspend the writing thread
// (__GXCPInterruptHandler), and under the low watermark again, the underflow interrupt
// (bit 3) resumes it. Our GP takes any amount, so the CPU went on writing: Star Fox
// Adventures' opening movie got over 200 KB past a frame-end breakpoint (its FIFO is 256
// KB), and without the overflow stall it hung at the movie every time; with it, it plays
// on into the game (as Dolphin: CommandProcessor.cpp, SetCPStatusFromGPU, from the
// read/write distance).
static bool CP_OverHighWatermark()
{
    return s_cmdFifoHighMark && HeldDistance() > (int64_t)s_cmdFifoHighMark;
}
static bool CP_UnderLowWatermark()
{
    return HeldDistance() < (int64_t)s_cmdFifoLowMark;
}

static void CP_UpdateInterrupts()
{
    std::lock_guard lk(s_breakMutex);
    uint16_t ctrl = s_commandProcessorRegisters[1];
    bool bp = s_breakHit.load() && (ctrl & 0x22) == 0x22;
    // (the watermark interrupts only with GP reads on, as in Dolphin)
    bool over = (ctrl & 5) == 5 && CP_OverHighWatermark();
    bool under = (ctrl & 9) == 9 && CP_UnderLowWatermark();
    PI_SetInterrupt(INT_CAUSE_CP, bp || over || under);
}

// The CPU wrote more while the GP is held: the watermarks may have been crossed
static inline void CP_CheckWatermarks()
{
    if (s_gpStopAt.load(std::memory_order_relaxed) >= 0 && (s_commandProcessorRegisters[1] & 0xC)) CP_UpdateInterrupts();
}

// The GP has executed up to s_streamDone: hit an armed breakpoint it has reached.
static void CP_CheckBreakpoint()
{
    int64_t at = s_breakAt.load();
    if (at < 0 || s_streamDone.load() < at) return;
    std::lock_guard lk(s_breakMutex);
    if (s_breakAt.load() != at) return;   // re-armed meanwhile
    s_breakAt.store(-1);
    s_breakHit.store(true);
    BreakEventAdd('H', 0, 0, at);
    if (s_breakLogs < s_breakLogMax) { s_breakLogs++; LOG_INFO("GX: FIFO breakpoint hit at stream byte {}", at); }
    CP_UpdateInterrupts();
}

// (Re)arm the breakpoint at the address in s_cmdFifoBreakAddress: how far behind the GP's FIFO write
// pointer it is (the FIFO wraps between its base and end) gives its stream position. The GP's
// FIFO is the CPU's (PI registers) unless the CPU writes another one (s_fifoStreamPos).
// The breakpoint went off while GP reads were off: the GP stays put until reads come back on
// with it still off (the ctrl write) or a breakpoint is armed again (CP_ArmBreakpoint)
static bool s_releaseDeferred = false;

// Let the stopped GP read on (the breakpoint turned off). Called with s_breakMutex held.
static void CP_ReleaseGP()
{
    s_releaseDeferred = false;
    int64_t was = s_gpStopAt.exchange(-1);
    if (was >= 0)
    {
        s_releasedAt = was;   // (CP_ArmBreakpoint: armed there again)
        s_releasedMax = std::max(s_releasedMax, was);
        s_releasedWptr = s_streamW.load() - (int64_t)s_burstBytesCollected;
        GX_KickGPU();         // the GP reads on
    }
}

static void CP_ArmBreakpoint()
{
    {
        std::lock_guard lk(s_breakMutex);
        s_releaseDeferred = false;   // (still stopped where it was: the new address decides)
        uint32_t base = PI_GetFifoBase(), end = PI_GetFifoEnd();
        uint32_t wptr = PI_GetFifoWptr() & 0x1FFFFFFF, brk = s_cmdFifoBreakAddress & 0x1FFFFFE0;
        // the PI write pointer only moves in whole bursts: the partial one is after it
        int64_t wptrPos = s_streamW.load() - s_burstBytesCollected;
        // the GP reads a FIFO of its own (the CPU writes another): the breakpoint is in that one
        // (also when it is the CPU's again by now: its commands are still in RAM, not sent)
        if (GPFifoPending(s_cmdFifoStartAddress & 0x1FFFFFE0))
        {
            // in a FIFO the CPU filled that the GP hasn't been given yet: where it is in the
            // stream is known once it is handed over (FeedGPFifo, then armed again)
            s_breakHit.store(false);
            s_breakAt.store(-1);
            CP_UpdateInterrupts();
            return;
        }
        const FifoStreamPos* gp = RecordingToRAM() ? FifoStreamPosOf(s_cmdFifoStartAddress & 0x1FFFFFE0) : nullptr;
        if (gp)
        {
            base = s_cmdFifoStartAddress & 0x1FFFFFE0;
            end = s_cmdFifoEndAddress & 0x1FFFFFE0;
            wptr = gp->wptr;
            wptrPos = gp->pos;
        }
        // the ring's size: the 32-byte line AT the end address is its last (FifoAddr,
        // AdvanceWptr; the SDK sets the end to base + size - 4). Taken as end - base, a
        // breakpoint the write pointer had wrapped past was put 32 bytes too far on: Star
        // Fox Adventures' opening movie fills its 256 KB FIFO, and the GP ran on past the
        // next frame's PE token, which follows its frame-end breakpoint by 25 bytes
        uint32_t size = end > base ? end - base + 32 : 0;
        uint32_t behind = wptr >= brk ? wptr - brk : (size ? wptr + size - brk : 0);
        int64_t at = wptrPos - (int64_t)behind;
        // the stream has bytes in between that the FIFO doesn't (s_orphans): further back by
        // them. Star Fox Adventures redirects the pipe about 60 times between two frames of
        // its loading screen, and with 38 such bytes left in, its frame-end breakpoint fell
        // past the next frame's PE token: the GP showed two frames at once, the game's
        // retrace callback (token == last shown + 1) never matched again, and it hung.
        for (auto it = s_orphans.rbegin(); it != s_orphans.rend() && it->end > at; ++it)
            if (it->end <= wptrPos) at -= it->n;
        // An address "behind" the write pointer by more than half the ring is really a little
        // ahead of it, where the CPU writes next (the distance is taken backwards around the
        // ring, which can't tell the two apart): the hardware GP, which reads right behind
        // the CPU, gets there only once the CPU has written that far. Call of Duty 2 arms one
        // there (with the breakpoint interrupt off), and read as a full lap behind, its
        // position was long passed (or before the stream's start, clamped to 0): the GP
        // stopped at once and for good, before the game's draw-done. (A frame-end breakpoint
        // just behind the write pointer, which games do use, stays where it is.)
        // But not when that address is at or after where the GP was last stopped and let go:
        // the hardware GP is at or past that point and reads up to the write pointer, so it
        // gets there in this lap. Rogue Squadron II keeps the GP a frame behind the CPU (it
        // stops it at each frame's end and lets it go when the next frame is done), with
        // frames of 36 KB in a 64 KB FIFO: each frame-end breakpoint is more than half the
        // ring behind the write pointer, and taken for a lap ahead, the GP's stops were a
        // frame late until the game's frame queue waited for a frame end that never came.
        // (Only soon after it was let go: it reads on from there, and with over half the FIFO written since it
        // has long passed such an address; one that far behind the write pointer is a little ahead of it,
        // a lap later. Taken for this lap, it stopped the GP at once, at a place it had left.)
        // The same for an address at or after the stop the GP has now, which it is held at or on its
        // way to: it can't be past that, so it gets to the address in this lap. (Exactly: the FIFO line
        // before the stop is already read, and comes a lap later.) Call of Duty 2 never
        // turns the breakpoint off in a level, it only moves it on, so s_releasedMax said nothing: once
        // a frame there was over half its 408 KB FIFO, the stop at the frame's first marker went a lap
        // too far on, the GP ran through all of its markers, and the game waited a second for each
        // frame, took the GP for hung and started graphics again (3 fps in its first level).
        // Also while the CPU's pipe writes a display list: the GP's FIFO is one the CPU wrote straight
        // to it then (its record: gp), and both positions are in the same stream.
        const int64_t stopNow = s_gpStopBase == base ? s_gpStopAt.load() : -1;
        const bool sinceStop = (!gp || gp->linked) && stopNow >= 0 && at >= stopNow;
        const bool justLetGo = !gp && s_releasedMax >= 0 && at + 32 >= s_releasedMax && wptrPos - s_releasedWptr <= size / 2;
        bool sinceLetGo = at >= 0 && (sinceStop || justLetGo);
        // Nor can it be before the point where the game last gave the GP this FIFO empty
        // (s_gpFreshFloor): the hardware GP's read pointer started there, so the address is
        // where the CPU writes next lap. Call of Duty 2 re-initialises GX after each of its
        // front end's movies (GXInit: both pointers back at the FIFO's start) and then arms
        // the breakpoint at the last frame end's address from before, now ahead of the write
        // pointer; taken as 145 KB behind it, the GP stopped there for good and the front end
        // froze about half the time
        // The same holds for the GP's own FIFO worked out from its record, when that FIFO is the
        // one set empty there: Call of Duty 2 (8023B308) swaps in a FIFO of its own and back,
        // setting its own again empty, and re-arms the frame-end breakpoint at an address in
        // it from before. Its record still had the write pointer from before the swap, so the
        // address mapped to the old frame end, long passed: the GP stopped there for good and
        // the game waited for the FIFO to drain (8023B370) forever (1 boot in 4-15).
        bool beforeFresh = !gp && s_gpFreshFloor >= 0 && at < s_gpFreshFloor;
        // (there, from where it was set empty: the address is that far on from its write pointer then)
        const bool fromFresh = gp && size && s_gpFreshFloor >= 0 && at < s_gpFreshFloor && base == s_gpFreshBase;
        // (Either way the position is counted on from the write pointer, not a lap back and then a
        // lap on: the bytes orphaned during the last lap are not between here and there. Taken off
        // all the same, they put the stop that many bytes too early, 1,595 in Call of Duty 2 and
        // 4,206 in Spider-Man 2, so a breakpoint the game had left on ahead of the write pointer
        // stopped the GP inside, or before, the commands of the GXInit that follows a FIFO reset,
        // and both games then waited for read idle forever. Bytes orphaned later, before the
        // write pointer gets there, move the stop on: OrphanPartialBurst.)
        if (fromFresh)
        {
            const uint32_t fw = s_gpFreshWptr & 0x1FFFFFE0;
            at = StreamPosAfter(s_gpFreshFloor, (int64_t)(brk >= fw ? brk - fw : brk + size - fw));
        }
        else if (size && (at < 0 || beforeFresh || (behind > size / 2 && !sinceLetGo)))
            at = StreamPosAfter(wptrPos, (int64_t)size - (int64_t)behind);
        // Armed again at the address the GP was just let go from: the hardware GP has read
        // on past it by then (it runs on the moment the breakpoint goes off), so it doesn't
        // stop there again. Ours stood still until its thread got to run, and a breakpoint
        // armed again in between stopped it at once, before the game's draw-done (Call of
        // Duty 2 waited in GXDrawDone forever)
        // An address outside the FIFO never matches the read pointer: no stop (Call of Duty
        // 2 arms one at 0; its stream position was clamped to the start and stopped the GP)
        bool outside = size && (brk < (base & 0x1FFFFFE0) || brk > (end & 0x1FFFFFE0));
        // Nor one the game saved before the last FIFO reset (GXAbortFrame): the commands it marks
        // the end of are gone, and in the FIFO started over the address is just some place in the
        // new commands. The reset turns the breakpoint off (GX_ResetFifo), but this SDK's library
        // keeps its own copy of the control register and writes the breakpoint back on with the
        // next GXSetGPFifo, at the old address; and Treyarch's engine arms the next frame's saved
        // end from its retrace callback, whenever that comes. In Spider-Man 2 both were inside the
        // first 0x8C0 bytes, GXInit's: the GP stopped there and the game waited for it to read
        // idle forever. (That is the game's own bug, and by Dolphin's code the console stops there
        // too, but only if the movie before it ended with the write pointer that near the FIFO's
        // start.)
        const bool beforeReset = !outside && FromBeforeReset(brk);
        // ...unless the game has put the GP's read pointer back before it since (GXSetGPFifo
        // with saved pointers, the write pointer at or past it): the hardware GP reads up to
        // it again and stops there, a hit at once. Pokemon XD hands frames over that way: its
        // breakpoint callback turns the breakpoint off, sets the GP's FIFO again with the read
        // pointer 64 bytes before it and turns it back on, and waits for the next hit; taken
        // for "already left", none came, and its intro waited for it forever.
        bool rereads = false;
        if (s_cpRptrSet && size)
        {
            uint32_t r = s_cmdFifoReadPosition & 0x1FFFFFE0, w = s_cmdFifoWritePosition & 0x1FFFFFE0;
            uint32_t toBrk = brk >= r ? brk - r : brk + size - r, toW = w >= r ? w - r : w + size - r;
            rereads = toBrk > 0 && toBrk <= toW;
        }
        s_cpRptrSet = false;
        if (!outside && !beforeReset && rereads && at >= 0 && at == s_releasedAt)
        {
            s_releasedAt = -1;
            s_breakAt.store(-1);
            s_gpStopAt.store(at);
            s_gpStopBase = base;
            s_breakHit.store(true);
            BreakEventAdd('A', brk, 'R', at);
            if (s_breakLogs < s_breakLogMax) { s_breakLogs++; LOG_INFO("GX: FIFO breakpoint armed again at stream byte {}, the read pointer put back before it: hit again", at); }
            CP_UpdateInterrupts();
            return;
        }
        // Nor does one before the furthest point the GP was stopped at and let go from, in the
        // FIFO the CPU writes to the GP: the hardware GP has read on past that point, so it
        // gets to the address only a lap later. Call of Duty 2 arms one at an earlier frame's
        // end (a saved write pointer, 8023C3F4) and then waits in GXDrawDone for the commands
        // after it; 47-150 KB "behind", under half its ring, it stopped our GP at once and for
        // good about two minutes in. (Dolphin's GP compares its real read pointer; ours is
        // always caught up, so where a hardware GP would be is known only from where it was
        // let go. A FIFO handed over from RAM has its own stream positions: not there. More
        // than a burst before it: the write pointer's position leaves out the partial burst
        // after it, so a frame-end breakpoint at the write pointer can be a few bytes before
        // where the GP was let go; Batman: Dark Tomorrow's then no longer stopped the GP.)
        bool passed = !gp && at >= 0 && s_releasedMax >= 0 && at + 32 < s_releasedMax;
        if (outside || beforeReset || (at >= 0 && at == s_releasedAt) || passed)
        {
            s_releasedAt = -1;
            s_breakHit.store(false);
            s_breakAt.store(-1);
            if (s_gpStopAt.exchange(-1) >= 0) GX_KickGPU();   // it was stopped: it reads on
            BreakEventAdd('A', brk, beforeReset ? 'O' : 'L', at);
            if (s_breakLogs < s_breakLogMax)
            {
                s_breakLogs++;
                if (outside) LOG_INFO("GX: FIFO breakpoint at {:08x}, outside the FIFO {:08x}-{:08x}: not stopping", brk, base, end);
                else if (beforeReset) LOG_INFO("GX: FIFO breakpoint at {:08x}, an address from before the FIFO reset: not stopping", brk);
                else LOG_INFO("GX: FIFO breakpoint armed again at stream byte {}, which the GP already left: not stopping", at);
            }
            CP_UpdateInterrupts();
            return;
        }
        s_breakHit.store(false);
        s_breakAt.store(at < 0 ? 0 : at);
        int64_t oldStop = s_gpStopAt.exchange(at < 0 ? 0 : at);
        s_gpStopBase = base;
        if (oldStop >= 0 && at > oldStop) GX_KickGPU();   // moved on: read up to the new one
        BreakEventAdd('A', brk, 'S', at < 0 ? 0 : at);
        if (s_breakLogs < s_breakLogMax)
        {
            s_breakLogs++;
            LOG_INFO("GX: FIFO breakpoint at {:08x} (write pointer {:08x}, {} bytes behind): stream byte {}, "
                     "read so far {}", brk, wptr, behind, at, s_streamDone.load());
        }
        CP_UpdateInterrupts();
    }
    CP_CheckBreakpoint();   // already executed past it
}

// How far the GP (our graphics thread) is behind the CPU in the FIFO the CPU writes: bytes it
// has been sent and not read yet, not counting what it is held back from by a breakpoint
// (HeldDistance, which the status bits report as before). -1: can't tell (the GP reads a FIFO
// the CPU filled in RAM, or the CPU's writes go elsewhere): the caller waits for it instead.
static bool GpThreadRunning();   // (the GPU thread section below)
static void PublishToGp();
static int64_t GpLag()
{
    if (!GpThreadRunning()) return 0;
    if ((s_cmdFifoStartAddress & 0x1FFFFFE0) != (PI_GetFifoBase() & 0x1FFFFFE0) || RecordingToRAM()) return -1;
    PublishToGp();   // (what the CPU wrote is the GP's to read: a game polling these reads must see it move)
    int64_t behind = s_streamW.load() - (int64_t)s_burstBytesCollected - s_streamDone.load();
    return std::max<int64_t>(0, behind - HeldDistance());
}
// Commands sent that the graphics thread hasn't run yet (or it can't be told), and no
// breakpoint where it would stop before them: native_gx.cpp's polling functions wait for it
// only then (a GP held at a breakpoint is the game's to release; waiting for it would hang)
bool GX_GpBehind() { return s_gpStopAt.load() < 0 && GpLag() != 0; }

// The read pointer `lag` bytes back from the write pointer, wrapped inside the FIFO
static uint32_t GpReadPointer(int64_t lag)
{
    if (!lag) return s_cmdFifoWritePosition;
    int64_t base = s_cmdFifoStartAddress & 0x1FFFFFE0, end = s_cmdFifoEndAddress & 0x1FFFFFE0;
    int64_t size = end - base + 32;   // (the end address is the FIFO's last 32-byte line)
    int64_t r = (int64_t)(s_cmdFifoWritePosition & 0x1FFFFFE0) - lag;
    if (size > 0) while (r < base) r += size;
    return (uint32_t)r | (s_cmdFifoWritePosition & 0xE0000000);
}

uint16_t CP_Read16(uint32_t off)
{
    GX_PipeTake();   // (the GX natives read these directly, not through hw/mmio.cpp)
    // The status and the FIFO pointers describe the GP's progress. Dolphin's dual core answers
    // them from where its GPU thread has got to, without waiting for it (Fifo.cpp: SyncGPU does
    // nothing outside its deterministic mode, and SyncGPUForRegisterAccess waits only when the
    // CPU is too far ahead, with "Sync GPU thread" on). Ours waited for the graphics thread to
    // finish everything sent so far on every such read, which took the two threads' overlap
    // away: Super Mario Sunshine reads them some 30 times a frame (the read pointer and the
    // read/write distance, through its graphics FIFO checks), and in gameplay its game thread
    // waited 13 ms a frame there on a desktop PC; on a phone, where the graphics thread takes
    // 18-24 ms a frame, the game thread waited for most of it. Now they report where the
    // graphics thread is (GpLag): read pointer = write pointer - lag, distance = lag, and
    // "read idle" / "commands idle" only once it has caught up, so a game that waits for the
    // GP still waits for it, by polling, as on the hardware. Where the lag can't be told, the
    // read waits as before. (RECOMP_SYNC_GPU_READS=1: always wait, as before; a test aid.)
    static const bool alwaysSync = getenv("RECOMP_SYNC_GPU_READS") != nullptr;
    int64_t lag = 0;
    if (off == 0x00 || (off >= 0x30 && off <= 0x3A))
    {
        lag = alwaysSync ? -1 : GpLag();
        if (lag < 0)
        {
            GX_SyncGPUFor(GameWait::GfxStatus);
            lag = 0;
        }
        // (a game polling these until the graphics thread catches up spins on them: let the
        // core go meanwhile, which on a phone may be the one the graphics thread needs)
        else if (lag > 0)
            std::this_thread::yield();
    }
    auto lo16 = [](uint32_t r) { return (uint16_t)(r & 0xFFFF); };
    auto hi16 = [](uint32_t r) { return (uint16_t)(r >> 16); };
    switch (off)
    {
    case 0x00:
        // status: the FIFO is empty (under the low watermark, bit 1) and the GP is idle for
        // reads and commands (bits 2, 3). Not over the high watermark (bit 0) and no
        // breakpoint hit (bit 4): a game whose hang check sees "over the high watermark"
        // with a read pointer that never moves (ours equals the write pointer) decides
        // the GP has hung (Thousand-Year Door's DEMO library did, and its diagnosis
        // overflowed a thread stack; bit 0 is set now only with the GP held at a breakpoint
        // and the CPU far past it: CP_OverHighWatermark). Read idle stays set even with the GP held at a
        // breakpoint (Dolphin would clear it while commands wait after it): Call of Duty 2
        // waits for read idle with the GP stopped at a breakpoint it armed ahead of it, and
        // went no further.
        // Not idle for reads, though, while the GP is held at a breakpoint with commands
        // written after it: the hardware GP has those still to read (Dolphin's read idle is
        // read pointer == write pointer: CommandProcessor.cpp, SetCpStatusRegister).
        // Rogue Squadron II waits for read idle before it gives the GP
        // another FIFO, which on the hardware means its frame queue has drained: each frame
        // end's breakpoint hit, the last one turned off. Taken as idle at once, it switched
        // with a frame still queued in the old FIFO, whose breakpoint then never came.
        // (Only when the GP reads the FIFO the CPU writes: the stop is a position in the
        // CPU's stream then. A FIFO handed over from RAM, Pokemon XD's, has its own.)
        // Bits 0 and 1: over the high / under the low watermark (CP_OverHighWatermark).
        {
            // The CP's interrupt follows what the status says now (its line is a function of the
            // FIFO's state on the hardware): one raised when the FIFO was a few bytes over the high
            // watermark stayed raised after it was back on it, so the SDK's handler
            // (__GXCPInterruptHandler) found no overflow in the status, did nothing and was
            // called again at once: Star Fox Adventures took it some 800,000 times in 45 s (2.3
            // million status reads), the FIFO held at exactly its high watermark
            // behind a frame-end breakpoint
            if (PI_Read32(0x00) & INT_CAUSE_CP) CP_UpdateInterrupts();
            bool held = HeldDistance() > 32;
            // (read idle and commands idle: not while the graphics thread is still behind, GpLag)
            return (CP_OverHighWatermark() ? 0x0001 : 0) | (CP_UnderLowWatermark() ? 0x0002 : 0) |
                   (held || lag ? 0 : 0x0004) | (lag ? 0 : 0x0008) | (s_breakHit.load() ? 0x0010 : 0);
        }
    case 0x02: return s_commandProcessorRegisters[1];   // control
    case 0x20: return lo16(s_cmdFifoStartAddress);
    case 0x22: return hi16(s_cmdFifoStartAddress);
    case 0x24: return lo16(s_cmdFifoEndAddress);
    case 0x26: return hi16(s_cmdFifoEndAddress);
    case 0x28: return lo16(s_cmdFifoHighMark);
    case 0x2A: return hi16(s_cmdFifoHighMark);
    case 0x2C: return lo16(s_cmdFifoLowMark);
    case 0x2E: return hi16(s_cmdFifoLowMark);
    // read/write distance and read pointer: where the GX thread has got to (lag, above)
    case 0x30: return lo16((uint32_t)lag);
    case 0x32: return hi16((uint32_t)lag);
    case 0x34: return lo16(s_cmdFifoWritePosition);
    case 0x36: return hi16(s_cmdFifoWritePosition);
    case 0x38: return lo16(GpReadPointer(lag));
    case 0x3A: return hi16(GpReadPointer(lag));
    case 0x3C: return lo16(s_cmdFifoBreakAddress);
    case 0x3E: return hi16(s_cmdFifoBreakAddress);
    default: return s_commandProcessorRegisters[(off >> 1) & 63];
    }
}

void CP_Write16(uint32_t off, uint16_t v)
{
    GX_PipeTake();
    // the low half of a 32-bit register at the even offset, the high half at +2
    auto lo = [v](uint32_t& r) { r = (r & 0xFFFF0000u) | v; };
    auto hi = [v](uint32_t& r) { r = (r & 0x0000FFFFu) | ((uint32_t)v << 16); };
    switch (off)
    {
    case 0x20: lo(s_cmdFifoStartAddress); break;
    case 0x22: hi(s_cmdFifoStartAddress); break;
    case 0x24: lo(s_cmdFifoEndAddress); break;
    case 0x26: hi(s_cmdFifoEndAddress); break;
    case 0x28: lo(s_cmdFifoHighMark); break;
    case 0x2A: hi(s_cmdFifoHighMark); break;
    case 0x2C: lo(s_cmdFifoLowMark); break;
    case 0x2E: hi(s_cmdFifoLowMark); break;
    case 0x30: lo(s_cmdFifoGameSpan); break;
    case 0x32: hi(s_cmdFifoGameSpan); break;
    case 0x34: lo(s_cmdFifoWritePosition); break;
    case 0x36: hi(s_cmdFifoWritePosition); break;
    case 0x38: lo(s_cmdFifoReadPosition); break;
    case 0x3A:
        hi(s_cmdFifoReadPosition);
    {
        s_cpRptrSet = s_cpRptrWritten = true;   // (GXSetGPFifo: CP_ArmBreakpoint, FeedGPFifo)
        // the GP's FIFO set empty (read = write pointer; GXSetGPFifo writes the read pointer
        // last): from here on it has read nothing older (s_gpFreshFloor)
        if ((s_cmdFifoReadPosition & 0x1FFFFFE0) == (s_cmdFifoWritePosition & 0x1FFFFFE0))
        {
            s_gpFreshFloor = s_streamW.load() - (int64_t)s_burstBytesCollected;
            BreakEventAdd('F', s_cmdFifoStartAddress, s_cmdFifoWritePosition, s_gpFreshFloor);
            s_gpFreshBase = s_cmdFifoStartAddress & 0x1FFFFFE0;
            s_gpFreshWptr = s_cmdFifoWritePosition;
        }
        break;
    }
    // the SDK writes the low half, then the high half: re-arm once the address is whole
    case 0x3C:   // stop address, bits 0-15
        lo(s_cmdFifoBreakAddress);
        break;
    case 0x3E:   // stop address, bits 16-31: sent last, so the address is complete here
    {
        hi(s_cmdFifoBreakAddress);
        constexpr uint16_t breakpointEnable = 0x0002;
        if ((s_commandProcessorRegisters[1] & breakpointEnable) != 0) CP_ArmBreakpoint();
        break;
    }
    case 0x02:
    {
        // control: turning the breakpoint on arms it; off clears a hit (the SDK's CP
        // interrupt handler turns it off before calling the game's callback)
        uint16_t old = s_commandProcessorRegisters[1];
        s_commandProcessorRegisters[1] = v;
        if ((v ^ old) & 0x23) BreakEventAdd('C', old, v, s_gpStopAt.load());   // (reads / breakpoint / its interrupt)
        // (RECOMP_GX_BREAK_LOG: reads / breakpoint / its interrupt switched, with where the GP is)
        if (s_breakLogMax > 6 && ((v ^ old) & 0x23) && s_breakLogs < s_breakLogMax)
        {
            s_breakLogs++;
            LOG_INFO("GX: CP control {:04x} -> {:04x} (stop {}, hit {}, sent {}, read {})", old, v, s_gpStopAt.load(),
                     s_breakHit.load(), s_streamW.load() - (int64_t)s_burstBytesCollected, s_streamDone.load());
        }
        // GP reads switched on (GXSetGPFifo ends with it)
        if ((v & 1) && !(old & 1))
        {
            // A breakpoint outside the GP's FIFO now no longer stops it: the hardware compares
            // the read pointer with the address. Its stream position kept the GP stopped for
            // good: TimeSplitters: Future Perfect switched FIFOs with one armed, then waited
            // for a draw-done after it
            uint32_t brk = s_cmdFifoBreakAddress & 0x1FFFFFE0, base = s_cmdFifoStartAddress & 0x1FFFFFE0, end = s_cmdFifoEndAddress & 0x1FFFFFE0;
            if (s_gpStopAt.load() >= 0 && brk && (brk < base || (end > base && brk > end)))
            {
                std::lock_guard lk(s_breakMutex);
                s_breakAt.store(-1);
                if (s_gpStopAt.exchange(-1) >= 0) GX_KickGPU();
                if (s_breakLogs < s_breakLogMax) { s_breakLogs++; LOG_INFO("GX: FIFO breakpoint {:08x} is outside the GP's FIFO {:08x}-{:08x} now: it reads on", brk, base, end); }
            }
            FeedGPFifo();   // a FIFO the CPU (or the game itself) filled in RAM
            // A breakpoint already on is in this FIFO now, perhaps: the hardware compares the
            // read pointer with its address all the time, so it stops the GP here too. Pokemon
            // XD arms one in the FIFO it is filling (taken as outside the GP's then) and makes
            // that FIFO the GP's afterwards
            if ((v & 2) && (old & 2)) CP_ArmBreakpoint();
        }
        // GP link switched on (GXSetCPUFifo of the GP's FIFO): what the CPU wrote to it
        // unlinked is in RAM, between the read and write pointers (RecordingToRAM)
        if ((v & 0x10) && !(old & 0x10) && (v & 1)) FeedGPFifo();
        if ((v & 2) && !(old & 2)) CP_ArmBreakpoint();
        else if (!(v & 2))
        {
            std::lock_guard lk(s_breakMutex);
            s_breakAt.store(-1);
            s_breakHit.store(false);
            // Breakpoint off with GP reads off: the hardware GP can't move, so it is still where
            // it stopped when reads come back on (or when a breakpoint is armed again first).
            // The SDK's GXEnableBreakPt does exactly that: reads off, breakpoint off, on again
            // at the new address, reads on. Let go at once, ours ran on in between (or not,
            // depending on when its thread got to run), and the new breakpoint, if at or behind
            // where it had stopped, counted as one it had already left. Call of Duty 2 keeps
            // the GP a frame behind that way: each frame's end lets it go up to the start of
            // the frame just written, and the game waits for the PE token there. Never held,
            // the GP had passed that token before the game began waiting for it, so every
            // frame waited out a one-second timeout (1 fps).
            if (!(v & 1)) s_releaseDeferred = s_gpStopAt.load() >= 0;
            else CP_ReleaseGP();
        }
        // reads back on with the breakpoint still off: the GP goes on from where it stood
        if (s_releaseDeferred && (v & 1) && !(v & 2))
        {
            std::lock_guard lk(s_breakMutex);
            CP_ReleaseGP();
        }
        CP_UpdateInterrupts();
        break;
    }
    case 0x06:
        // PERF_SELECT (GXSetGPMetric; Nicktoons MLB reads it back): kept and read back, three
        // bits of it, as Dolphin's CommandProcessor (a write mask of 0x0007)
        s_commandProcessorRegisters[3] = v & 7;
        break;
    default:
        s_commandProcessorRegisters[(off >> 1) & 63] = v;
        break;
    }
}

// ------------------------------------------------------------------ the GP's command buffer
// Command bytes the GP holds and has not run yet start at s_unparsedBytes[s_parseOffset] (GX thread, or
// the CPU thread without one)
static std::vector<uint8_t> s_unparsedBytes;
static size_t s_parseOffset = 0;
static int64_t s_fifoAppended = 0;     // bytes ever appended to s_unparsedBytes
static int64_t s_runBase = 0;          // stream position of the commands RunCommands has (diagnostics)
// the last draw parsed (opcode, vertices, vertex size, where it ended), for the unknown-
// opcode error: a vertex size that differs from the game's shows up right after a draw
static struct
{
    uint8_t op;      // the draw's opcode
    uint16_t count;  // vertices
    uint32_t size;   // bytes per vertex
    uint32_t end;    // where it ended (stream byte, or offset in a display list)
} s_lastDraw{};

// big-endian reads from the command stream
static inline uint16_t BE16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }
static inline uint32_t BE32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

// A CP register load from the command stream (vertex formats, array bases and strides)
static void LoadCPReg(uint8_t reg, uint32_t v)
{
    // The CP decodes only part of the address, as Dolphin does (CPMemory.cpp): any of
    // 0x30-0x3F / 0x40-0x4F is a matrix index register, 0x50-0x5F / 0x60-0x6F the vertex
    // descriptor's halves, and 0x78-0x7F, 0x88-0x8F, 0x98-0x9F the VAT groups of formats
    // 0-7 again. Stored at the written address, a write to such a mirror would leave the
    // real register as it was, and every draw with it would get the wrong vertex size
    uint8_t group = reg & 0xF0;
    if (group >= 0x30 && group <= 0x60) reg = group;
    else if (group >= 0x70 && group <= 0x90) reg = group | (reg & 7);
    GxTimer t(GxStep::CPLoad);
    gxstats::Count(GxCount::CPLoads);
    // (the matrix index registers end the batch: only when they change, as the XF loads)
    if (g_gx.cp[reg] == v && reg >= 0x30 && reg < 0x50) return;
    g_gx.cp[reg] = v;
    Render_OnCP(reg);
}

// renderer.cpp: draw the batch built so far; write EFB copies still waiting for RAM
void Render_Flush();
void Render_FlushRamCopies();

// Where an XF word lives: memory below 0x1000, registers at 0x1000-0x10FF, nothing above
static uint32_t* XFSlot(uint32_t addr)
{
    if (addr < 0x1000) return &g_gx.xfmem[addr];
    if (addr < 0x1100) return &g_gx.xfregs[addr - 0x1000];
    return nullptr;
}

// XF load from the command stream: `count` big-endian words from `addr` on. Loads that change
// nothing are skipped without ending the batch: TTYD (Rogueport) sends about 5,800 XF loads a
// frame, mostly repeating what is there, and a flush for each cost a GPU upload per load.
// Shared by both transform loads: nothing happens unless some incoming word is new; then the
// pending batch is drawn, every word with a home is written, and the renderer hears the range
template <typename SlotLookup>
static void ApplyTransformWords(uint32_t firstAddress, uint32_t wordCount, const uint8_t* bigEndianWords,
                                SlotLookup slotLookup)
{
    bool anyWordDiffers = false;
    for (uint32_t wordIndex = 0; !anyWordDiffers && wordIndex < wordCount; ++wordIndex)
    {
        const uint32_t* slot = slotLookup(firstAddress + wordIndex);
        anyWordDiffers = slot != nullptr && *slot != BE32(bigEndianWords + 4 * wordIndex);
    }
    if (!anyWordDiffers) return;
    Render_Flush();
    for (uint32_t wordIndex = 0; wordIndex < wordCount; ++wordIndex)
    {
        if (uint32_t* slot = slotLookup(firstAddress + wordIndex); slot != nullptr)
            *slot = BE32(bigEndianWords + 4 * wordIndex);
    }
    Render_OnXF(firstAddress, wordCount);
}

static void LoadXF(uint16_t transformAddress, uint8_t wordCount, const uint8_t* bigEndianWords)
{
    GxTimer transformLoadTimer(GxStep::XFLoad);
    gxstats::Count(GxCount::XFLoads);
    ApplyTransformWords(transformAddress, wordCount, bigEndianWords, XFSlot);
}

// Indexed XF load (arrays 12-15): words from guest RAM at the array's base + index * stride.
// word: index in bits 16-31, word count - 1 in bits 12-15, XF address in bits 0-11.
static void LoadIndexedXF(int arrayNumber, uint32_t commandWord)
{
    static constexpr uint32_t transformAddressField = 0xFFF;
    const uint32_t arrayIndex = commandWord >> 16;
    const uint32_t wordCount = 1 + ((commandWord >> 12) & 0xF);
    const uint32_t transformAddress = commandWord & transformAddressField;
    const uint32_t arrayBase = g_gx.cp[CP_ARRAY_BASE + arrayNumber];
    const uint32_t arrayStride = g_gx.cp[CP_ARRAY_STRIDE + arrayNumber];
    const uint32_t sourceAddress = arrayBase + arrayIndex * arrayStride;
    // words that would come from outside guest RAM: the whole load is dropped, untimed
    if (!PhysRangeOk(sourceAddress, wordCount * 4)) return;   // not all of it in RAM: nothing loaded (nor counted or timed)
    GxTimer transformLoadTimer(GxStep::XFLoad);
    gxstats::Count(GxCount::XFLoads);
    auto wrappedTransformSlot = [](uint32_t address) -> uint32_t* {
        return g_gx.xfmem + (address & transformAddressField);
    };
    ApplyTransformWords(transformAddress, wordCount, PhysPtr(sourceAddress), wrappedTransformSlot);
}

// The command stream's draw-done (BP 0x45): the draw-done interrupt goes pending
static void GX_PE_Finish()
{
    gxstats::Count(GxCount::DrawDones);
    std::lock_guard lk(s_pixelEngineLock);
    s_peFinishCount++;
    s_drawDoneInterruptPending = true;
    PE_UpdateInterrupts();
}

// The command stream's token (BP 0x47 without, 0x48 with the token interrupt)
static void GX_StoreTokenAndNotify(uint16_t token, bool raise)
{
    gxstats::Count(GxCount::Tokens);
    std::lock_guard lk(s_pixelEngineLock);
    s_lastStreamToken = token;
    if (raise)
    {
        s_tokenInterruptPending = true;
        PE_UpdateInterrupts();
    }
}

// BP load from the command stream: register in the top byte, value in the low 24 bits
static void LoadBP(uint32_t word)
{
    GxTimer t(GxStep::BP);
    gxstats::Count(GxCount::BPLoads);
    const uint32_t reg = word >> 24, value = word & 0xFFFFFF;
    // a mask applies to the one write that follows it
    const uint32_t mask = g_gx.bpMaskValue;
    g_gx.bpMaskValue = 0xFFFFFF;
    if (reg == 0xFE)
    {
        g_gx.bpMaskValue = value;
        return;
    }
    const uint32_t oldValue = g_gx.bp[reg];
    const uint32_t newValue = (oldValue & ~mask & 0xFFFFFF) | (value & mask);
    // Draw what is pending first when the register changes, and always for registers whose
    // write starts something: EFB copy (0x52), bounding box resets (0x55, 0x56: earlier draws
    // must not count toward the new box), performance counter reset (0x57, the same), TLUT
    // load (0x65), and the TEV colour registers (0xE0-0xE7: each address holds a colour and a
    // konst register, picked by a bit of the value, so an equal value can still change one)
    const bool always = reg == 0x52 || reg == 0x55 || reg == 0x56 || reg == 0x57 || reg == 0x65 ||
                        (reg >= 0xE0 && reg <= 0xE7);
    if (always || newValue != oldValue) Render_Flush();
    g_gx.bp[reg] = newValue;
    // draw-done (0x45 with bit 1) and tokens (0x47, 0x48): EFB copies bound for RAM are written
    // first, so the game finds them there once it sees the interrupt or the token
    const bool drawDone = reg == 0x45 && (newValue & 2);
    if (drawDone || reg == 0x47 || reg == 0x48) Render_FlushRamCopies();
    if (drawDone) GX_PE_Finish();
    else if (reg == 0x47) GX_StoreTokenAndNotify((uint16_t)newValue, false);
    else if (reg == 0x48) GX_StoreTokenAndNotify((uint16_t)newValue, true);
    Render_OnBP(reg, oldValue, newValue);
}

static size_t RunCommands(const uint8_t* p, size_t n, bool fromDisplayList);

// the display list running, for diagnostics
static uint32_t s_runningListAddress = 0, s_runningListLength = 0;

// A display list call: its commands run from guest RAM
static void CallDisplayList(uint32_t addr, uint32_t size)
{
    gxstats::Count(GxCount::DisplayLists);
    s_runningListAddress = addr;
    s_runningListLength = size;
    // a display list outside RAM (a corrupt command stream: NFS Hot Pursuit 2 called one at
    // 01C008E0, past the 24 MiB) has nothing to run; reading it crashed the program
    if (!PhysRangeOk(addr, size))
    {
        static int warned = 0;
        if (warned++ < 4) LOG_WARN("GX: display list at {:08x} ({:x} bytes) is outside RAM: skipped", addr, size);
        return;
    }
    // (a command cut off at the list's end has no more bytes to come: dropped)
    RunCommands(PhysPtr(addr), size, true);
}

// ------------------------------------------------------------------ command decoding (RunCommands)
// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Ported from Dolphin, commit 44f6a70: Source/Core/VideoCommon/OpcodeDecoding.h (Opcode,
// Primitive, the Callback interface, detail::RunCommand, RunCommand, Run) and
// OpcodeDecoding.cpp (RunCallback). Changes for RecompArch:
// - one callback, FifoCallback, that calls this file's LoadCPReg / LoadXF / LoadIndexedXF /
//   LoadBP / CallDisplayList and Render_Draw; no preprocess pass, no cycle counts, no
//   asserts, no OPCODE_CALLBACK macros. Statistics are counted in those handlers; FIFO
//   recording is done where the bytes enter the stream (ToStream), so OnCommand does nothing.
// - OnIndexedLoad takes the CP array (12-15) and the raw command word (LoadIndexedXF decodes
//   it); OnBP's value is handed on as one BP word.
// - unknown opcodes: 0x01-0x07, 0x3F, 0x44, 0x48 take one byte; any other ends the burst (all
//   bytes given are consumed). A display list's address also has its top three bits cleared.
// - GetVertexSize uses GX_ComputeLayout, cached per VAT slot; a draw of 0 vertices calls nothing.
// - OnPrimitiveIncomplete hook, and diagnostics for hang reports (s_lastDraw, logs).
namespace OpcodeDecoder
{
using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;

static inline u32 BE24(const u8* p) { return ((u32)p[0] << 16) | ((u32)p[1] << 8) | p[2]; }

enum class Opcode
{
  GX_NOP = 0x00,

  GX_LOAD_BP_REG = 0x61,
  GX_LOAD_CP_REG = 0x08,
  GX_LOAD_XF_REG = 0x10,
  GX_LOAD_INDX_A = 0x20,
  GX_LOAD_INDX_B = 0x28,
  GX_LOAD_INDX_C = 0x30,
  GX_LOAD_INDX_D = 0x38,

  GX_CMD_CALL_DL = 0x40,
  GX_CMD_UNKNOWN_METRICS = 0x44,
  GX_CMD_INVL_VC = 0x48,

  GX_PRIMITIVE_START = 0x80,
  GX_PRIMITIVE_END = 0xbf,
};

constexpr u8 GX_PRIMITIVE_MASK = 0x78;
constexpr u32 GX_PRIMITIVE_SHIFT = 3;
constexpr u8 GX_VAT_MASK = 0x07;

// These values are the values extracted using GX_PRIMITIVE_MASK
// and GX_PRIMITIVE_SHIFT.
// GX_DRAW_QUADS_2 behaves the same way as GX_DRAW_QUADS.
enum class Primitive : u8
{
  GX_DRAW_QUADS = 0x0,           // 0x80
  GX_DRAW_QUADS_2 = 0x1,         // 0x88
  GX_DRAW_TRIANGLES = 0x2,       // 0x90
  GX_DRAW_TRIANGLE_STRIP = 0x3,  // 0x98
  GX_DRAW_TRIANGLE_FAN = 0x4,    // 0xA0
  GX_DRAW_LINES = 0x5,           // 0xA8
  GX_DRAW_LINE_STRIP = 0x6,      // 0xB0
  GX_DRAW_POINTS = 0x7           // 0xB8
};

// RecompArch: unknown bytes that take one byte and decoding goes on (the rest end the burst)
static constexpr bool IsOneByteUnknown(u8 opcode)
{
  return (opcode >= 0x01 && opcode <= 0x07) || opcode == 0x3F ||
         opcode == static_cast<u8>(Opcode::GX_CMD_UNKNOWN_METRICS) ||
         opcode == static_cast<u8>(Opcode::GX_CMD_INVL_VC);
}

// Interface for the Run and RunCommand functions below.
class Callback
{
public:
  virtual ~Callback() = default;

  // Called on any XF command.
  virtual void OnXF(u16 address, u8 count, const u8* data) = 0;
  // Called on any CP command.
  virtual void OnCP(u8 command, u32 value) = 0;
  // Called on any BP command.
  virtual void OnBP(u8 command, u32 value) = 0;
  // Called on any indexed XF load command (array 12-15, the command's word).
  virtual void OnIndexedLoad(int array, u32 value) = 0;
  // Called on any primitive command.
  virtual void OnPrimitiveCommand(OpcodeDecoder::Primitive primitive, u8 vat, u32 vertex_size,
                                  u16 num_vertices, const u8* vertex_data) = 0;
  // RecompArch: a primitive command whose vertices are not all there yet (data[0] is opcode).
  virtual void OnPrimitiveIncomplete(const u8* data, u8 vat, u32 vertex_size, u16 num_vertices) = 0;
  // Called on a display list.
  virtual void OnDisplayList(u32 address, u32 size) = 0;
  // Called on any NOP commands (which are all merged into a single call).
  virtual void OnNop(u32 count) = 0;
  // Called on an unknown opcode, or an opcode that is known but not implemented.
  // data[0] is opcode.
  virtual void OnUnknown(u8 opcode, const u8* data) = 0;

  // Called on ANY command.  The first byte of data is the opcode.  Size will be at least 1.
  // This function is called after one of the above functions is called.
  virtual void OnCommand(const u8* data, u32 size) = 0;

  // Size of one vertex in the command stream for this VAT slot.
  virtual u32 GetVertexSize(u8 vat) = 0;
};

namespace detail
{
// Main logic; split so that the main RunCommand can call OnCommand with the returned size.
static inline u32 RunCommand(const u8* data, u32 available,
                             std::derived_from<Callback> auto& callback)
{
  if (available < 1)
    return 0;

  const Opcode cmd = static_cast<Opcode>(data[0]);

  switch (cmd)
  {
  case Opcode::GX_NOP:
  {
    u32 count = 1;
    while (count < available && static_cast<Opcode>(data[count]) == Opcode::GX_NOP)
      count++;
    callback.OnNop(count);
    return count;
  }

  case Opcode::GX_LOAD_CP_REG:
  {
    if (available < 6)
      return 0;

    const u8 cmd2 = data[1];
    const u32 value = BE32(&data[2]);

    callback.OnCP(cmd2, value);

    return 6;
  }

  case Opcode::GX_LOAD_XF_REG:
  {
    if (available < 5)
      return 0;

    const u32 cmd2 = BE32(&data[1]);
    const u16 base_address = cmd2 & 0xffff;

    const u16 stream_size_temp = cmd2 >> 16;
    const u8 stream_size = (stream_size_temp & 0xf) + 1;

    if (available < u32(5 + stream_size * 4))
      return 0;

    callback.OnXF(base_address, stream_size, &data[5]);

    return 5 + stream_size * 4;
  }

  case Opcode::GX_LOAD_INDX_A:  // Used for position matrices
  case Opcode::GX_LOAD_INDX_B:  // Used for normal matrices
  case Opcode::GX_LOAD_INDX_C:  // Used for postmatrices
  case Opcode::GX_LOAD_INDX_D:  // Used for lights
  {
    if (available < 5)
      return 0;

    const u32 value = BE32(&data[1]);

    // Map the command byte to its ref array.
    // GX_LOAD_INDX_A (32 = 8*4) . CPArray::XF_A (4+8 = 12)
    // GX_LOAD_INDX_B (40 = 8*5) . CPArray::XF_B (5+8 = 13)
    // GX_LOAD_INDX_C (48 = 8*6) . CPArray::XF_C (6+8 = 14)
    // GX_LOAD_INDX_D (56 = 8*7) . CPArray::XF_D (7+8 = 15)
    const int ref_array = (static_cast<u8>(cmd) / 8) + 8;

    callback.OnIndexedLoad(ref_array, value);
    return 5;
  }

  case Opcode::GX_CMD_CALL_DL:
  {
    if (available < 9)
      return 0;

    const u32 address = BE32(&data[1]);
    const u32 size = BE32(&data[5]);

    // Force 32-byte alignment for both the address and the size.
    // (RecompArch: the address's top three bits are dropped too: a physical address)
    callback.OnDisplayList(address & 0x1FFFFFE0, size & ~31u);
    return 9;
  }

  case Opcode::GX_LOAD_BP_REG:
  {
    if (available < 5)
      return 0;

    const u8 cmd2 = data[1];
    const u32 value = BE24(&data[2]);

    callback.OnBP(cmd2, value);

    return 5;
  }

  default:
    if (cmd >= Opcode::GX_PRIMITIVE_START && cmd <= Opcode::GX_PRIMITIVE_END)
    {
      if (available < 3)
        return 0;

      const u8 cmdbyte = static_cast<u8>(cmd);
      const OpcodeDecoder::Primitive primitive = static_cast<OpcodeDecoder::Primitive>(
          (cmdbyte & OpcodeDecoder::GX_PRIMITIVE_MASK) >> OpcodeDecoder::GX_PRIMITIVE_SHIFT);
      const u8 vat = cmdbyte & OpcodeDecoder::GX_VAT_MASK;

      const u32 vertex_size = callback.GetVertexSize(vat);
      const u16 num_vertices = BE16(&data[1]);

      if (available < 3 + num_vertices * vertex_size)
      {
        callback.OnPrimitiveIncomplete(data, vat, vertex_size, num_vertices);
        return 0;
      }

      callback.OnPrimitiveCommand(primitive, vat, vertex_size, num_vertices, &data[3]);

      return 3 + num_vertices * vertex_size;
    }
  }

  callback.OnUnknown(static_cast<u8>(cmd), data);
  // RecompArch: a byte that is no command at all means the stream is out of step; what
  // follows can't be decoded, so the rest of what was given is dropped
  return IsOneByteUnknown(static_cast<u8>(cmd)) ? 1 : available;
}
}  // namespace detail

static inline u32 RunCommand(const u8* data, u32 available,
                             std::derived_from<Callback> auto& callback)
{
  const u32 size = detail::RunCommand(data, available, callback);
  if (size > 0)
  {
    callback.OnCommand(data, size);
  }
  return size;
}

static inline u32 Run(const u8* data, u32 available, std::derived_from<Callback> auto& callback)
{
  u32 size = 0;
  while (size < available)
  {
    const u32 command_size = RunCommand(&data[size], available - size, callback);
    if (command_size == 0)
      break;
    size += command_size;
  }
  return size;
}

// ---- RecompArch's side: the vertex layout cache, the log limits and the callback

// The layout of each VAT slot and the registers it came from (vertex descriptor, the slot's
// three VAT words): computed again only when one of them differs
struct CachedLayout
{
  bool valid = false;
  u32 vcdLo = 0, vcdHi = 0, vatA = 0, vatB = 0, vatC = 0;
  VertexLayout layout{};
};
static CachedLayout s_layouts[8];

static const VertexLayout& LayoutFor(u8 vat)
{
  CachedLayout& c = s_layouts[vat & 7];
  const u32 lo = g_gx.cp[CP_VCD_LO], hi = g_gx.cp[CP_VCD_HI];
  const u32 a = g_gx.cp[CP_VAT_A + vat], b = g_gx.cp[CP_VAT_B + vat], cc = g_gx.cp[CP_VAT_C + vat];
  if (!c.valid || c.vcdLo != lo || c.vcdHi != hi || c.vatA != a || c.vatB != b || c.vatC != cc)
  {
    GX_ComputeLayout(vat, c.layout);
    c.valid = true;
    c.vcdLo = lo, c.vcdHi = hi, c.vatA = a, c.vatB = b, c.vatC = cc;
  }
  return c.layout;
}

// how many of each message have been logged
static int s_unknownLogs = 0, s_strayLogs = 0, s_zeroSizeLogs = 0, s_bigDrawLogs = 0, s_nestedDLLogs = 0;
constexpr int kUnknownLogMax = 20;

static std::string HexBytes(const u8* p, size_t n)
{
  std::string s;
  for (size_t i = 0; i < n; i++) s += std::format("{}{:02x}", i ? " " : "", p[i]);
  return s;
}

static std::string LastDrawText()
{
  return std::format("last draw {:02x} x{} of {} bytes ending at {}", s_lastDraw.op, s_lastDraw.count,
                     s_lastDraw.size, s_lastDraw.end);
}

static std::string VertexRegsText(u8 vat)
{
  return std::format("VCD {:08x} {:08x}, VAT{} {:08x} {:08x} {:08x}", g_gx.cp[CP_VCD_LO], g_gx.cp[CP_VCD_HI], vat,
                     g_gx.cp[CP_VAT_A + vat], g_gx.cp[CP_VAT_B + vat], g_gx.cp[CP_VAT_C + vat]);
}

class FifoCallback final : public Callback
{
public:
  FifoCallback(const u8* start, u32 size, bool in_display_list)
      : m_start(start), m_size(size), m_in_display_list(in_display_list)
  {
  }

  void OnXF(u16 address, u8 count, const u8* data) override { LoadXF(address, count, data); }
  void OnCP(u8 command, u32 value) override { LoadCPReg(command, value); }
  void OnBP(u8 command, u32 value) override { LoadBP(((u32)command << 24) | value); }
  void OnIndexedLoad(int array, u32 value) override { LoadIndexedXF(array, value); }

  void OnPrimitiveCommand(OpcodeDecoder::Primitive primitive, u8 vat, u32 vertex_size, u16 num_vertices,
                          const u8* vertex_data) override
  {
    const u8 op = (u8)(0x80 | ((u8)primitive << GX_PRIMITIVE_SHIFT) | vat);
    s_lastDraw = { op, num_vertices, vertex_size, Position(vertex_data + num_vertices * vertex_size) };
    if (num_vertices == 0)
      return;
    if (vertex_size == 0 && s_zeroSizeLogs < 5)
    {
      s_zeroSizeLogs++;
      LOG_WARN("GX: draw {:02x} of {} vertices has a vertex size of 0 ({}; {})", op, num_vertices,
               VertexRegsText(vat), m_in_display_list ? "in a display list" : "in the FIFO");
    }
    Render_Draw((int)primitive, vat, num_vertices, vertex_data, LayoutFor(vat));
  }

  void OnPrimitiveIncomplete(const u8* data, u8 vat, u32 vertex_size, u16 num_vertices) override
  {
    // a FIFO draw this big that is still waiting for its vertices is likely a misread command
    // (the caller waits for more bytes as usual; this only says so for a hang report)
    const size_t need = 3 + (size_t)num_vertices * vertex_size;
    if (m_in_display_list || need <= 256 * 1024 || s_bigDrawLogs >= 5)
      return;
    s_bigDrawLogs++;
    const size_t off = (size_t)(data - m_start), before = std::min<size_t>(off, 48);
    LOG_ERROR("GX: draw {:02x} x{} needs {} bytes, {} here, at stream byte {}; before it: {}; {}; {}", data[0],
              num_vertices, need, m_size - off, Position(data), HexBytes(data - before, before), LastDrawText(),
              VertexRegsText(vat));
  }

  void OnDisplayList(u32 address, u32 size) override
  {
    if (m_in_display_list)
    {
      // the hardware doesn't call a display list from one: skipped
      if (s_nestedDLLogs < 5)
      {
        s_nestedDLLogs++;
        LOG_WARN("GX: display list {:08x} ({:x} bytes) called inside display list {:08x}: ignored", address,
                 size, s_runningListAddress);
      }
    }
    else
    {
      CallDisplayList(address, size);
    }
  }

  void OnNop(u32) override {}

  void OnUnknown(u8 opcode, const u8* data) override
  {
    if (opcode == static_cast<u8>(Opcode::GX_CMD_UNKNOWN_METRICS) ||
        opcode == static_cast<u8>(Opcode::GX_CMD_INVL_VC))
      return;   // (metrics / vertex cache invalidate: nothing to do)
    if (IsOneByteUnknown(opcode))
    {
      // stray bytes some games send (Datel discs, Mario Party 5, Prince of Persia): skipped
      if (s_strayLogs < 5)
      {
        s_strayLogs++;
        LOG_WARN("GX: stray byte {:02x} in the command stream: skipped", opcode);
      }
      return;
    }
    if (s_unknownLogs > kUnknownLogMax)
      return;
    if (s_unknownLogs++ == kUnknownLogMax)
    {
      LOG_ERROR("GX: further unknown opcodes are not logged (suppressed)");
      return;
    }
    const size_t off = (size_t)(data - m_start), before = std::min<size_t>(off, 48);
    const size_t at = std::min<size_t>(m_size - off, 24);
    std::string where = m_in_display_list ?
        std::format("offset {} of display list {:08x} ({:x} bytes)", off, s_runningListAddress, s_runningListLength) :
        std::format("stream byte {}", Position(data));
    LOG_ERROR("GX: unknown opcode {:02x} at {}; the rest of the {} bytes dropped; before: {}; at: {}; {}", opcode,
              where, m_size, HexBytes(data - before, before), HexBytes(data, at), LastDrawText());
  }

  // (FIFO recordings take the bytes in ToStream, display lists from RAM: nothing to do here)
  void OnCommand(const u8*, u32) override {}

  u32 GetVertexSize(u8 vat) override { return LayoutFor(vat).size; }

private:
  // where p is: an offset in the display list, or the FIFO stream's byte position (low 32 bits)
  u32 Position(const u8* p) const
  {
    const u32 off = (u32)(p - m_start);
    return m_in_display_list ? off : (u32)(s_runBase + off);
  }

  const u8* m_start;
  u32 m_size;
  bool m_in_display_list;
};
}  // namespace OpcodeDecoder

// Decodes the commands in p[0..n) and returns how many bytes were used: whole commands only;
// a command whose bytes are not all here yet is left for the next call with more
static size_t RunCommands(const uint8_t* p, size_t n, bool fromDisplayList)
{
    const uint32_t size = (uint32_t)std::min<size_t>(n, UINT32_MAX);
    OpcodeDecoder::FifoCallback callback(p, size, fromDisplayList);
    return OpcodeDecoder::Run(p, size, callback);
}

// Runs the whole commands the GP holds; a command still missing bytes stays for the next run
static void ProcessFifo()
{
    const size_t bufferedBytes = s_unparsedBytes.size();
    size_t avail = bufferedBytes - s_parseOffset;   // held but not yet run
    // stopped at the FIFO breakpoint: execute nothing past it (commands that cross it wait)
    int64_t stop = s_gpStopAt.load();
    if (stop >= 0)
    {
        int64_t pos = s_fifoAppended - (int64_t)avail;   // stream position of s_unparsedBytes[s_parseOffset]
        avail = stop <= pos ? 0 : (size_t)std::min<int64_t>((int64_t)avail, stop - pos);
    }
    s_runBase = s_fifoAppended - (int64_t)(s_unparsedBytes.size() - s_parseOffset);
    const size_t used = avail ? RunCommands(s_unparsedBytes.data() + s_parseOffset, avail, false) : 0;
    s_parseOffset += used;
    gxstats::Count(GxCount::CommandBytes, used);
    gxstats::Count(GxCount::FifoRuns);
    GxTimer t(GxStep::FifoEnd);
    // everything appended has been read: executed, or waiting for the rest of a command
    s_streamDone.store(s_fifoAppended);
    CP_CheckBreakpoint();
    // drop what has run from the front: when all of it has, or once over 1 MiB has
    if (s_parseOffset == s_unparsedBytes.size())
        s_unparsedBytes.clear();
    else if (s_parseOffset > (1u << 20))
        s_unparsedBytes.erase(s_unparsedBytes.begin(), s_unparsedBytes.begin() + (ptrdiff_t)s_parseOffset);
    else
        return;
    s_parseOffset = 0;
}

// Where the gather pipe's byte `off` bytes past the write pointer goes in the CPU FIFO. The
// 32-byte line AT the end address is the FIFO's last: the write pointer wraps to the base
// after it (Dolphin, HW/GPFifo.cpp: "if (wptr == end) wptr = base; else wptr += 32"), so
// the FIFO holds base..end+32, as FeedGPFifo reads a wrapped one.
static inline uint32_t FifoAddr(uint32_t off)
{
    uint32_t w = PI_GetFifoWptr(), end = PI_GetFifoEnd(), base = PI_GetFifoBase();
    uint32_t a = w + off;
    if (end > base && w <= end + 31 && a >= end + 32) a = base + (a - (end + 32));
    return a;
}

// The CPU's gather pipe sent `bytes` (whole 32-byte bursts) on: the PI write pointer follows
static void AdvanceWptr(uint32_t bytes)
{
    // Move WPTR on by 32-byte rows, wrapping as FifoAddr
    uint32_t w = PI_GetFifoWptr();
    uint32_t end = PI_GetFifoEnd(), base = PI_GetFifoBase();
    for (uint32_t i = 0; i < bytes; i += 32)
    {
        if (end > base && (w & ~31u) >= (end & ~31u)) w = base;
        else w += 32;
    }
    PI_SetFifoWptr(w);
}

// ------------------------------------------------------------------ the GX (GPU) thread
// As Dolphin's dual-core mode (Fifo.cpp RunGpuLoop): the CPU thread only appends command
// bytes to a ring with one producer; the GX thread moves them into s_unparsedBytes and runs them. The
// CPU waits for it only to read GP state or when the ring is full. PE interrupts are raised
// from the GX thread.
bool g_gpuThread = true;   // (the settings turn it off)

// The ring: the CPU thread writes, the GX thread reads; positions only grow (taken modulo the size)
static constexpr size_t HANDOFF_BUFFER_BYTES = size_t{ 32 } * 1024 * 1024;
static uint8_t* s_handoffBuffer{};
static size_t s_producerBytesWritten{};               // CPU side: written so far, published or not
static std::atomic_size_t s_consumableLimit{};    // what the GX thread may take
static std::atomic_size_t s_consumedCount{};    // what the GX thread has taken
// Sleeping and waking on both sides
static std::atomic_bool s_renderThreadDozing{};   // the GX thread is going to sleep, or asleep
static std::atomic_int s_gameThreadWaiters{};     // how many CPU waits on the GX thread are under way
static PlatformEvent *s_renderThreadWakeEvent{}, *s_gameThreadWakeEvent{};   // wakes the GX thread; wakes a CPU wait
static std::mutex s_renderThreadBusyLock{};           // the GX thread owns it while commands run
static bool s_renderThreadLaunched{};
static std::atomic_bool s_contextAsked{};   // the CPU thread holds the GP and needs OpenGL's context (GX_SyncGPUFor)
static std::atomic_bool s_gpKick{};     // set when a breakpoint lets the GP read further

// Bytes that skip the ring: straight into the GP's buffer, both stream counters moved on
static void AppendToCommandBuffer(const uint8_t* commandBytes, size_t byteCount)
{
    const auto signedByteCount = static_cast<int64_t>(byteCount);
    s_unparsedBytes.insert(s_unparsedBytes.end(), commandBytes, commandBytes + byteCount);
    s_fifoAppended += signedByteCount;
    s_streamW.fetch_add(signedByteCount);
}

static void GX_KickGPU()
{
    if (!s_renderThreadLaunched)
    {
        ProcessFifo();
        return;
    }
    s_gpKick.store(true);
    s_renderThreadWakeEvent->Set();
}

// OpenGL's context to a thread that waits for it, or to the CPU thread in GX_SyncGPUFor
static void LetContextGo()
{
    const bool asked = s_contextAsked.load();
    Gfx_ThreadDone(!asked);
    if (!asked) return;
    s_contextAsked = false;
    s_gameThreadWakeEvent->Set();
}

// the GP for the GX thread (timed: the CPU thread holds it while it reads GP state or shows a
// picture). With OpenGL, the CPU thread showing a picture waits for the context, which this
// thread may still have from its last draw: it lets it go while it waits, else both would wait
// for ever (a breakpoint let the GP read on, and the VI showed a picture before this thread
// had looked)
static std::unique_lock<std::mutex> LockGP()
{
    GxTimer lockStepTimer(GxStep::Lock);   // charged while this thread waits for the lock
    std::unique_lock<std::mutex> graphicsProcessorLock(s_renderThreadBusyLock, std::defer_lock);
    if (Gfx_CallsRecorded()) graphicsProcessorLock.lock();   // (no context to let go)
    while (!graphicsProcessorLock.owns_lock() && !graphicsProcessorLock.try_lock())
    {
        LetContextGo();
        std::this_thread::yield();   // (mostly it is held for a moment only: no sleep)
    }
    return graphicsProcessorLock;
}

static void RenderThreadLoop()
{
    Thread_SetName("GX");
    gxstats::t_gx = true;   // (RECOMP_GX_STATS times this thread's steps)
    void Crash_SetGxThread();   // (kernel/crash.h)
    Crash_SetGxThread();
    // Idle, it spins a moment for the next commands only right after it ran some: a burst of
    // commands usually comes in pieces. Woken from its sleep with nothing new (the safety
    // timeout), it goes straight back to sleep. It used to spin again after every 2 ms wake:
    // in a 30 fps game's idle 25 ms, a dozen spins of 2,000 pauses, so most of the thread's
    // time on the core was spinning (TTYD's Rogueport: the thread's own code 78% of its busy
    // samples, its command work 8%). On a phone that core and its power are what's short.
    bool justWorked = true;
    for (;;)
    {
        gxstats::Tick();
        if (s_gpKick.exchange(false))
        {
            // bytes it already holds that were past the breakpoint
            auto lk = LockGP();
            ProcessFifo();
        }
        const size_t r = s_consumedCount.load(std::memory_order_relaxed);
        const size_t w = s_consumableLimit.load(std::memory_order_acquire);
        if (w == r)
        {
            GxTimer idle(GxStep::Spin);
            gxstats::Count(GxCount::Idles);
            if (s_gameThreadWaiters.load()) s_gameThreadWakeEvent->Set();   // a CPU wait sees it caught up
            {
                // idle: what it recorded goes to the graphics API thread, or OpenGL's context to a
                // thread that waits for it. Recorded calls only with the GP's lock: the game's
                // thread records too while it holds that (a frame shown at the VI or from RAM), and
                // its half-written call was handed over and run with garbage (crashes in Paper
                // Mario: The Thousand-Year Door and Super Paper Mario, Dec 23 2026). OpenGL without
                // the lock: the thread holding it may be the one that waits for the context
                std::unique_lock<std::mutex> recording(s_renderThreadBusyLock, std::defer_lock);
                if (Gfx_CallsRecorded()) recording.lock();
                LetContextGo();
            }
            // Hold off sleep until 2000 yields pass (batch just done)
            if (justWorked)
                for (int i = 0; i < 2000 && s_consumableLimit.load(std::memory_order_acquire) == r && !s_gpKick.load(); i++)
                    YieldProcessor();
            justWorked = false;
            if (s_consumableLimit.load(std::memory_order_acquire) == r && !s_gpKick.load())
            {
                GxTimer asleep(GxStep::Sleep);
                // (sleeping, then the ring checked again; Publish stores the ring, then reads
                // this: both with full fences, so one of them sees the other and no wake is
                // missed. The timeout is only a safety net now, no longer how it noticed
                // commands that came while it fell asleep: 2 ms before)
                s_renderThreadDozing.store(true);
                std::atomic_thread_fence(std::memory_order_seq_cst);
                if (s_consumableLimit.load(std::memory_order_acquire) == r && !s_gpKick.load()) s_renderThreadWakeEvent->Wait(50);
                s_renderThreadDozing.store(false);
            }
            continue;
        }
        auto lk = LockGP();
        const size_t n = w - r;
        {
            // the new bytes onto the end of the command buffer (in two pieces if they wrap)
            GxTimer copy(GxStep::Copy);
            const size_t at = r % HANDOFF_BUFFER_BYTES, first = std::min(n, HANDOFF_BUFFER_BYTES - at);
            s_unparsedBytes.insert(s_unparsedBytes.end(), s_handoffBuffer + at, s_handoffBuffer + at + first);
            s_unparsedBytes.insert(s_unparsedBytes.end(), s_handoffBuffer, s_handoffBuffer + (n - first));
        }
        s_fifoAppended += (int64_t)n;
        std::atomic_store_explicit(&s_consumedCount, w, std::memory_order::release);   // the CPU may reuse it now
        ProcessFifo();
        justWorked = true;
    }
}

// What the CPU wrote is the GX thread's to take; wakes it if it sleeps
static void Publish()
{
    std::atomic_store_explicit(&s_consumableLimit, s_producerBytesWritten, std::memory_order::release);
    // full fence, matched by the one the GX thread takes after raising its sleeping flag (RenderThreadLoop):
    // either it sees the new position or this sees it asleep
    std::atomic_thread_fence(std::memory_order::seq_cst);
    const bool consumerAsleep = s_renderThreadDozing.load();
    if (consumerAsleep) s_renderThreadWakeEvent->Set();
}

// The CPU, held up by a full ring: everything handed over, the GX thread nudged whether it
// sleeps or not, then a wait of up to 1 ms, counted while it lasts
static void WaitForRingSpace()
{
    Publish();
    s_renderThreadWakeEvent->Set();
    s_gameThreadWaiters.fetch_add(1);
    s_gameThreadWakeEvent->Wait(1);
    s_gameThreadWaiters.fetch_sub(1);
}

// What was written goes to the GP: through the ring when its thread runs, else run right here
static void HandOverCommands()
{
    if (!s_renderThreadLaunched)
    {
        ProcessFifo();
        return;
    }
    Publish();
}
static bool GpThreadRunning() { return s_renderThreadLaunched; }
static void PublishToGp() { if (GpThreadRunning()) Publish(); }

// Waits until the GX thread has run everything the CPU wrote; the lock returned keeps it idle
// while the caller looks at GP or renderer state (EFB peeks). The wait is counted as `why`.
std::unique_lock<std::mutex> GX_SyncGPUFor(GameWait why)
{
    GX_PipeTake();
    if (!s_renderThreadLaunched) return std::unique_lock{ s_renderThreadBusyLock };   // nothing to wait for: just the lock
    Publish();
    std::unique_lock<std::mutex> lk;
    {
        GameWaitTimer waiting(why);
        s_gameThreadWaiters++;
        while (s_consumedCount.load(std::memory_order_acquire) != s_producerBytesWritten)
        {
            s_renderThreadWakeEvent->Set();
            s_gameThreadWakeEvent->Wait(1);
        }
        s_gameThreadWaiters--;
        // (taken once the GX thread has finished running what it took last; inside the
        // timer, so the time spent getting it is the game's wait, counted as `why`)
        lk = std::unique_lock<std::mutex>(s_renderThreadBusyLock);
    }
    // OpenGL: the caller will use the graphics API (all but the status reads), and the GX thread
    // may be asleep with the context. It is woken and has let it go when this returns: left to
    // OpenGL's Acquire, every picture shown at the VI waited for the GX thread's sleep to run out
    // (50 ms) and then for Acquire's own (up to 15 ms on Windows), and 60 fps games ran at 8 to 20
    if (why != GameWait::GfxStatus && !Gfx_CallsRecorded())
    {
        GameWaitTimer waiting(why);
        s_contextAsked = true;
        s_renderThreadWakeEvent->Set();
        while (s_contextAsked.load()) s_gameThreadWakeEvent->Wait(1);
    }
    return lk;
}
std::unique_lock<std::mutex> GX_SyncGPU() { return GX_SyncGPUFor(GameWait::Graphics); }

// Called by the VI (hw/vi.cpp) just before it raises a display interrupt: the GP catches up
// to a frame-end breakpoint whose commands the CPU has all sent already, so its CP
// interrupt comes before the VI's, as on the hardware, where the GP is done with a frame
// like that long before the next retrace. Ours runs on its own thread and can still be at
// it (a first draw that compiles shaders). Need for Speed: Nitro draws its loading screen
// from the VI's post-retrace callback and, when its two-frame queue is full, waits right
// there for the breakpoint callback to free a slot. Inside an interrupt handler nothing
// else can run (interrupts are off and the OS won't switch threads), so with the CP
// interrupt still behind the VI one it waited forever: a hang at boot, about 1 run in 6.
// (Only for the FIFO the CPU writes; at most 50 ms, and a breakpoint that took that long
// isn't waited for again.)
void GX_CatchUpToBreakpoint()
{
    if (!s_renderThreadLaunched) return;   // (GX on the CPU thread: it has run everything already)
    static int64_t s_gaveUpOn = -1;
    int64_t at = s_breakAt.load();
    if (at < 0 || at == s_gaveUpOn) return;
    if (s_streamW.load() - (int64_t)s_burstBytesCollected < at) return;   // its frame isn't all sent yet
    int64_t stop = s_gpStopAt.load();
    if (stop >= 0 && stop != at) return;   // the GP is held at an earlier one
    if ((s_cmdFifoStartAddress & 0x1FFFFFE0) != (PI_GetFifoBase() & 0x1FFFFFE0) || RecordingToRAM()) return;
    Publish();
    GameWaitTimer waiting(GameWait::Graphics);
    s_gameThreadWaiters++;
    auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    while (s_breakAt.load() == at && std::chrono::steady_clock::now() < until)
    {
        s_renderThreadWakeEvent->Set();
        s_gameThreadWakeEvent->Wait(1);
    }
    s_gameThreadWaiters--;
    if (s_breakAt.load() == at) s_gaveUpOn = at;
}

// FIFO recordings (fifo_record.h). The commands the GPU thread has and hasn't run yet: the
// rest of a command still being sent, or commands held at the FIFO breakpoint. Called with
// the GPU synced (GX_SyncGPU's lock held), when a recording starts: its first commands.
void GX_PendingCommands(std::vector<uint8_t>& out)
{
    out.assign(s_unparsedBytes.begin() + (ptrdiff_t)s_parseOffset, s_unparsedBytes.end());
}

// Playback: commands straight to the GP (no GPU thread, no CPU FIFO), run at once
void GX_PlayCommands(const uint8_t* b, size_t n)
{
    AppendToCommandBuffer(b, n);
    ProcessFifo();
}

// True while the gather pipe fills RAM instead of the FIFO the GP reads: a game redirects it
// with a PI base of 0 (end 0x04000000, the write pointer at the caller's buffer): Metroid
// Prime builds data that way, and it went to the GP as commands (unknown opcodes after
// the redirect's 32 bytes of padding).
static inline bool RecordingToRAM()
{
    constexpr uint32_t alignedPhysicalMask = 0x1FFFFFE0;   // 32-byte lines, physical address bits
    const uint32_t processorInterfaceBase = PI_GetFifoBase() & alignedPhysicalMask;
    // The CPU's writes reach the GP only while the two are linked (CP control bit 4, GP link
    // enable: GXSetCPUFifo of the GP's FIFO turns it on). Unlinked, the CPU only fills RAM,
    // even the GP's own FIFO, and the GP reads up to the write pointer the game gives it
    // (Dolphin, HW/GPFifo.cpp: the CP write pointer follows the gather pipe only with
    // bFF_GPLinkEnable). Pokemon XD never links: it fills a FIFO, then hands it over with
    // GXSetGPFifo. Taken as linked whenever the bases matched, its commands went straight to
    // the GP, past the breakpoint at a frame's end, and its breakpoint callback (which waits
    // for the GP to read idle at the breakpoint) waited forever.
    if (s_cmdFifoStartAddress == 0) return false;   // the GP has no FIFO yet
    constexpr uint16_t linkEnable = 0x0010;
    const bool basesDiffer = (s_cmdFifoStartAddress & alignedPhysicalMask) != processorInterfaceBase;
    const bool linkEnabled = (s_commandProcessorRegisters[1] & linkEnable) != 0;
    return basesDiffer || !linkEnabled;
}

// Bytes for the GP's command stream (the CPU thread; in order with the gather pipe's).
static void ToStream(const uint8_t* b, size_t n)
{
    if (g_fifoRecording) FifoRec_OnCommands(b, n);   // (a FIFO recording: fifo_record.h)
    if (s_renderThreadLaunched)
    {
        // (in pieces: a FIFO handed over from RAM can be bigger than the ring)
        while (n)
        {
            size_t part = std::min<size_t>(n, HANDOFF_BUFFER_BYTES / 2);
            while (s_producerBytesWritten + part - s_consumedCount.load(std::memory_order_acquire) > HANDOFF_BUFFER_BYTES)
            {
                GameWaitTimer waiting(GameWait::GfxRing);
                WaitForRingSpace();   // the ring is full: let the GX thread take some
            }
            const size_t at = s_producerBytesWritten % HANDOFF_BUFFER_BYTES;
            if (at + part <= HANDOFF_BUFFER_BYTES) std::memcpy(s_handoffBuffer + at, b, part);
            else for (size_t i = 0; i < part; i++) s_handoffBuffer[(s_producerBytesWritten + i) % HANDOFF_BUFFER_BYTES] = b[i];
            s_producerBytesWritten += part;
            b += part;
            n -= part;
            s_streamW += (int64_t)part;   // stream position, for the FIFO breakpoint
        }
        CP_CheckWatermarks();
    }
    else
    {
        AppendToCommandBuffer(b, n);   // no GX thread: the GP's buffer takes them as they are
        CP_CheckWatermarks();
    }
}

// FIFOs in RAM the CPU wrote commands into while the GP read another one (their base
// addresses). A display list is one; so is the other FIFO of a game that keeps two, the CPU
// filling one while the GP reads the other and swapping them every frame (Digimon Rumble
// Arena 2). Our GP doesn't read RAM, so when such a FIFO becomes the GP's (GP reads switched
// on, CP control bit 0), its commands from the read to the write pointer are handed to it
// then (FeedGPFifo).
static std::unordered_set<uint32_t> s_writtenFifos;
static bool GPFifoPending(uint32_t base) { return s_writtenFifos.count(base) != 0; }

static bool FeedGPFifo()
{
    uint32_t base = s_cmdFifoStartAddress & 0x1FFFFFE0;
    uint32_t end = s_cmdFifoEndAddress & 0x1FFFFFE0, r = s_cmdFifoReadPosition & 0x1FFFFFE0, w = s_cmdFifoWritePosition & 0x1FFFFFE0;
    bool written = s_writtenFifos.erase(base) != 0;
    // A FIFO the GP never had anything from (never fed, never written straight to it) with
    // commands between its read and write pointers: the game put them in RAM itself, not
    // through the gather pipe (Pokemon XD's last FIFO before its title). The hardware GP
    // reads RAM, so it gets them too. (Only such a FIFO: one the GP had commands from, set
    // again with other pointers, is fed only what the CPU wrote since. Call of Duty 2 sets
    // its FIFO again with pointers whose RAM holds commands the GP already had: fed again,
    // they hung it at boot.)
    const FifoStreamPos* had = FifoStreamPosOf(base);
    bool inRam = !written && r != w && !had;
    // The same commands again: the game wrote the GP's read pointer back to where they start
    // (GXSetGPFifo with the FIFO's saved pointers), and the hardware GP reads RAM, so it runs
    // them again. Pokemon XD keeps a FIFO of 0x60 bytes it hands to the GP once a frame
    // (004e1b60-004e1bc0: the frame's end, its copy to the XFB among it); given only the first
    // time, it never showed a frame after its boot screens. (A FIFO the CPU wrote straight to
    // the GP, linked, isn't one: the GP had everything in it as it was written. Call of Duty
    // 2's FIFO set again with old pointers and no read pointer written isn't either. Nor is
    // a FIFO the CPU once wrote straight to the GP, even after it moved on to another one:
    // RAM never had those commands. Rogue Leader saves its FIFO (the read pointer it reads
    // back can trail the write pointer while our graphics thread is still busy) and makes it
    // the GP's again later: the 32 bytes "again" were noise from RAM, unknown opcodes and a
    // moment of colour noise, or a hang with the GP stuck in a made-up command.)
    bool again = !written && !inRam && had && !had->linked && base != s_attachedBase && s_cpRptrWritten && r != w && had->wptr == w;
    s_cpRptrWritten = false;
    if (!written && !inRam && !again) return false;   // nothing the GP hasn't had already
    static int logs = 0;
    if (logs < 4)
    {
        logs++;
        // (and which FIFO the CPU last wrote straight to the GP, and the CPU's FIFO now)
        LOG_INFO("GX: the GP reads the FIFO at {:08x} the {} filled: {:08x}-{:08x} (end {:08x}); attached {:08x}, CPU FIFO {:08x}",
                 base, written ? "CPU" : "game", r, w, end, s_attachedBase, PI_GetFifoBase());
    }
    auto feed = [](uint32_t from, uint32_t to) {
        if (to > from && PhysRangeOk(from, to - from)) ToStream(PhysPtr(from), to - from);
    };
    if (r <= w) feed(r, w);
    else { feed(r, end + 32); feed(base, w); }   // wrapped at the end (its last 32 bytes included)
    s_cmdFifoReadPosition = s_cmdFifoWritePosition;
    s_fifoStreamPos[base] = { w, s_streamW.load() };   // its write pointer: the stream's end now
    HandOverCommands();
    return r != w;
}

// The gather pipe's bytes of the burst it is filling while the CPU writes to RAM (a display
// list, GXRedirectWriteGatherPipe): they reach RAM only as a whole 32-byte burst, as on the
// hardware (Dolphin, HW/GPFifo.cpp UpdateGatherPipe: bursts of 32 to the write pointer).
static uint8_t s_gatherBuf[32];
static bool s_gatherToRAM = false;   // the bytes counted by s_burstBytesCollected are in s_gatherBuf

// From the GP's FIFO with part of a burst already sent on: those bytes never reach the FIFO
// in RAM (s_orphans, for the breakpoint's stream distances)
static void OrphanPartialBurst()
{
    if (s_gatherToRAM || !s_burstBytesCollected) return;
    const int64_t end = s_streamW.load(), n = (int64_t)s_burstBytesCollected;
    s_orphans.push_back({ end, n });
    if (s_orphans.size() > 4096) s_orphans.pop_front();
    // a breakpoint armed ahead of the write pointer: these bytes come before it in the stream but
    // not in the FIFO, so it is that much further on
    std::lock_guard lk(s_breakMutex);
    const int64_t wptrPos = end - n;
    if (s_breakAt.load() > wptrPos) s_breakAt += n;
    if (s_gpStopAt.load() > wptrPos) s_gpStopAt += n;
}

// WPAR written (mtspr 921): the gather pipe is reset and the bytes of an unfinished burst are
// dropped (Dolphin, Interpreter_SystemRegisters.cpp mtspr SPR_WPAR: GPFifo::ResetGatherPipe).
// The SDK writes WPAR in GXRedirectWriteGatherPipe and GXRestoreWriteGatherPipe, right after
// padding the pipe with zeros: GXRestoreWriteGatherPipe's 31 zero bytes are left in the pipe
// and dropped here, so they never reach the redirect's buffer. Batman Begins skins its
// characters' vertices through a redirected pipe into a heap block exactly the size of the
// vertices (126 x 16 bytes = 63 whole bursts); ours wrote the 31 zero bytes on into RAM,
// past the vertices, over the guard words of its debug heap, which then hung the game.
void GX_ResetGatherPipe()
{
    GX_PipeTake();   // (staged bytes are in the hardware's pipe too: dropped with it below, as before)
    OrphanPartialBurst();
    s_burstBytesCollected = 0;
}

// The CPU's writes to the gather pipe: to the GP's command stream, or into RAM a burst at a
// time while the CPU's FIFO is not the GP's (RecordingToRAM)
static inline void Gather(const uint8_t* b, int n)
{
    // (the CPU's EFB pokes made before these commands reach the GX thread first: a draw or copy
    // after them sees them. renderer.cpp keeps them a batch at a time; one check when none)
    EFB_FlushPokes();
    // where the bytes go: the PI FIFO in RAM (bit 0 set, so a redirect to base 0 counts as one
    // too), or 0 for the GP's stream
    static uint32_t s_lastDest = 0;
    const bool rec = RecordingToRAM();
    const uint32_t dest = rec ? (PI_GetFifoBase() | 1u) : 0;
    if (dest != s_lastDest)
    {
        OrphanPartialBurst();   // (a burst bound for RAM that never filled is just dropped)
        s_lastDest = dest;
        s_burstBytesCollected = 0;
        if (rec) LOG_DEBUG("GX: gather pipe writes into RAM, FIFO at {:08x}", dest & ~1u);
    }
    s_gatherToRAM = rec;
    if (rec)
    {
        if (dest & 0x1FFFFFE0) s_writtenFifos.insert(dest & 0x1FFFFFE0);   // (not a redirect: no FIFO)
        for (int i = 0; i < n; i++)
        {
            s_gatherBuf[s_burstBytesCollected++] = b[i];
            if (s_burstBytesCollected < 32) continue;
            // a whole burst: to the write pointer (byte by byte: it can cross the FIFO's end
            // and wrap to its base; a display list buffer outside RAM has nothing to write to)
            for (uint32_t j = 0; j < 32; j++)
            {
                uint32_t a = FifoAddr(j);
                if (PhysRangeOk(a, 1)) *PhysPtr(a) = s_gatherBuf[j];
            }
            AdvanceWptr(32);
            s_burstBytesCollected = 0;
        }
        return;
    }
    ToStream(b, (size_t)n);
    s_burstBytesCollected += (uint32_t)n;
    if (s_burstBytesCollected >= 32)
    {
        // whole bursts move the write pointer; a partial one stays counted
        constexpr uint32_t burstBytes = 32;
        const uint32_t wholeBurstBytes = s_burstBytesCollected / burstBytes * burstBytes;
        AdvanceWptr(wholeBurstBytes);
        s_burstBytesCollected -= wholeBurstBytes;   // what is left belongs to the burst still filling
        // The GP reads this FIFO (it is the CPU's too) and has these bytes already: its
        // write and read pointers follow the CPU's, as the hardware's do when the FIFOs are
        // attached. Left where GXSetGPFifo put them, a game that saves the FIFO
        // (GXSaveGPFifo reads them back) and makes it the GP's again later would have
        // FeedGPFifo hand over everything from that old read pointer: bytes that went
        // straight to the GP and were never written to RAM
        s_cmdFifoWritePosition = s_cmdFifoReadPosition = PI_GetFifoWptr();
        // where this FIFO's write pointer is in the stream, for a breakpoint armed in it once
        // the CPU has moved on to another FIFO (CP_ArmBreakpoint). Every burst: kept in plain
        // variables, filed by base only when the FIFO changes
        uint32_t alignedInterfaceFifoStart = PI_GetFifoBase() & 0x1FFFFFE0;
        if (alignedInterfaceFifoStart != s_attachedBase)
        {
            if (s_attachedBase) s_fifoStreamPos[s_attachedBase] = s_attachedPos;
            s_attachedBase = alignedInterfaceFifoStart;
        }
        s_attachedPos = { PI_GetFifoWptr() & 0x1FFFFFE0, s_streamW.load() - (int64_t)s_burstBytesCollected, true };
        // the GP gets the gather pipe's data a whole burst at a time: only now is it handed
        // over. The bytes of a partial burst wait for the burst that completes them (or for
        // the explicit flush and frame-end paths)
        if (s_renderThreadLaunched) Publish();
        else ProcessFifo();
    }
}

// Values written to the gather pipe, most significant byte first
void GPFifo_Write8(uint8_t v) { Gather(&v, 1); }
void GPFifo_Write16(uint16_t v)
{
    const uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v };
    Gather(b, 2);
}
void GPFifo_Write32(uint32_t v)
{
    const uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    Gather(b, 4);
}

// The command port's staged bytes (hw/mmio.cpp gx_pipe_flush): Gather takes any number of bytes
// as it took them one store at a time (a burst completed or crossed is the same), so the stream,
// the write pointer and what reaches RAM are as before
void GPFifo_WriteBytes(const uint8_t* b, uint32_t n)
{
    NativeReport_GxPipe(RecordingToRAM());   // (native_report.h: the native port's takes)
    Gather(b, (int)n);
}

// PI FIFO reset (PI 0x18 bit 0; GXAbortFrame and the SDK's abort on a reset): the gather
// pipe and the GP's unread commands are dropped, as Dolphin does (HW/ProcessorInterface.cpp
// PI_FIFO_RESET: GPFifo::ResetGatherPipe, CommandProcessorManager::ResetFifo and
// Fifo::ResetVideoBuffer). A command cut off by it would otherwise take the first bytes the
// game sends afterwards as its rest.
void GX_ResetFifo()
{
    auto lk = GX_SyncGPU();   // everything handed to the GPU thread is in s_unparsedBytes now
    size_t dropped = s_unparsedBytes.size() - s_parseOffset;
    s_unparsedBytes.clear();
    s_parseOffset = 0;
    s_burstBytesCollected = 0;
    lk.unlock();   // (the breakpoint's lock is taken before the GPU's elsewhere: never the other way)
    BreakEventAdd('X', (uint32_t)dropped, 0, -1);
    {
        // The command processor's registers too: the FIFOs linked, everything else in the control
        // register off (GP reads, the breakpoint, the interrupts), the watermarks and the counter
        // select back to their defaults (Dolphin, VideoCommon/CommandProcessor.cpp
        // CommandProcessorManager::ResetFifo, called for PI_FIFO_RESET).
        std::lock_guard bl(s_breakMutex);
        s_commandProcessorRegisters[1] = 0x0010;
        s_commandProcessorRegisters[3] = 0;
        s_cmdFifoLowMark = 0;
        s_cmdFifoHighMark = (g_isGameCube ? 0x03FFFFFFu : 0x1FFFFFFFu) & ~31u;
        // a GP held at a breakpoint isn't any more; what was before the reset is gone, and with it
        // every stream position worked out from there
        s_breakAt.store(-1);
        s_gpStopAt.store(-1);
        s_breakHit.store(false);
        s_releaseDeferred = false;
        s_releasedAt = s_releasedMax = -1;
        s_orphans.clear();
        s_wptrReadsAtReset = s_wptrReadCount;
        CP_UpdateInterrupts();
    }
    static int logs = 0;
    if (dropped && logs < 4) { logs++; LOG_INFO("GX: FIFO reset: {} unread command bytes dropped", dropped); }
}

// Hands everything written so far to the GP: for when the game flushes (GXFlush pads with 32
// bytes) and before a frame is shown. (No callers at present.)
void GX_PublishPendingBytes()
{
    GX_PipeTake();
    HandOverCommands();
}

// For the hang watchdog (kernel/crash.cpp): how far the GPU thread got, what waits in its
// queue (bytes it has not parsed: a command it is waiting to see complete, and its first
// bytes) and the PE interrupt state.
std::string GX_DebugState()
{
    std::string s = std::format("thread={} ringW={} ringR={} cpuLocal={} gather={} sleeping={}", s_renderThreadLaunched,
                                s_consumableLimit.load(), s_consumedCount.load(), s_producerBytesWritten, s_burstBytesCollected, s_renderThreadDozing.load());
    // where gather-pipe writes go now: the GP's FIFO, or RAM (a display list being recorded)
    s += std::format(" | PI fifo base={:08x} wptr={:08x}, CP fifo base={:08x}, recording={}", PI_GetFifoBase(),
                     PI_GetFifoWptr(), s_cmdFifoStartAddress, RecordingToRAM());
    s += std::format(" | pe: ctrl={:x} finish={} ({} raised, {} acknowledged) token={} tokenValue={:04x}", s_pixelEngineInterruptEnables,
                     s_drawDoneInterruptPending, s_peFinishCount.load(), s_peFinishAcks.load(), s_tokenInterruptPending, s_lastStreamToken);
    // the FIFO breakpoint: where the GP stops (stream positions), and how far it has read
    s += std::format(" | cp: ctrl={:04x} break={:08x} breakAt={} stopAt={} hit={} released={} streamW={} read={}",
                     s_commandProcessorRegisters[1], s_cmdFifoBreakAddress, s_breakAt.load(), s_gpStopAt.load(), s_breakHit.load(), s_releasedAt,
                     s_streamW.load(), s_streamDone.load());
    // the GP's FIFO registers as the game set them (base-end, read and write pointers)
    s += std::format(" | gp fifo: {:08x}-{:08x} r={:08x} w={:08x}", s_cmdFifoStartAddress, s_cmdFifoEndAddress, s_cmdFifoReadPosition, s_cmdFifoWritePosition);
    // the last breakpoint events, oldest first (BreakEvent): kind a b pos sent read
    // (only if its lock is free: the stuck thread may hold it, and the report must not hang too)
    if (std::unique_lock lk(s_breakMutex, std::try_to_lock); lk.owns_lock())
    {
        unsigned n = std::min<unsigned>(s_breakEventCount, (unsigned)std::size(s_breakEvents));
        s += std::format(" | break events (fresh floor {}, released max {}):", s_gpFreshFloor, s_releasedMax);
        for (unsigned i = s_breakEventCount - n; i < s_breakEventCount; i++)
        {
            const BreakEvent& e = s_breakEvents[i % std::size(s_breakEvents)];
            s += std::format(" [{} {:x} {:x} {} {} {}]", e.kind, e.a, e.b, e.pos, e.sent, e.read);
        }
    }
    // unparsed bytes, under the GPU's lock: the GPU thread grows and trims s_unparsedBytes while it
    // works, and reading it meanwhile read freed memory (it could crash the hang report itself;
    // Dec 5 bug scan). Not waited for: the thread holding it may be the one that's stuck, so
    // tried for up to 100 ms, else left out. Only with the GPU thread: without it (single core,
    // FIFO playback) the game's own thread appends to s_unparsedBytes without that lock, so nothing
    // here makes reading it safe.
    std::unique_lock<std::mutex> gp(s_renderThreadBusyLock, std::defer_lock);
    for (int i = 0; s_renderThreadLaunched && i < 100 && !gp.try_lock(); i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!s_renderThreadLaunched)
        s += " | unparsed: not read (single core: the game's thread writes it)";
    else if (gp.owns_lock())
    {
        size_t left = s_unparsedBytes.size() > s_parseOffset ? s_unparsedBytes.size() - s_parseOffset : 0;
        s += std::format(" | unparsed={}:", left);
        for (size_t i = 0; i < std::min<size_t>(left, 24); i++) s += std::format(" {:02x}", s_unparsedBytes[s_parseOffset + i]);
        gp.unlock();
    }
    else
        s += " | unparsed: not read (the GPU thread holds its lock)";
    // written by the CPU but not handed over yet (a partial 32-byte burst), with the 32 bytes
    // before them
    if (s_renderThreadLaunched)
    {
        size_t w = s_consumableLimit.load(), from = w >= 32 ? w - 32 : 0;
        s += std::format(" | last handed over + not yet ({} bytes):", s_producerBytesWritten - w);
        for (size_t i = from; i < s_producerBytesWritten && i < from + 64; i++)
            s += std::format("{}{:02x}", i == w ? " ||" : " ", s_handoffBuffer[i % HANDOFF_BUFFER_BYTES]);
    }
    return s;
}

// Moves command processing to its own thread (after the renderer is set up)
void GX_StartThread()
{
    const bool threadWanted = g_gpuThread && !s_renderThreadLaunched;
    if (!threadWanted) return;
    void* ringPages = Platform_AllocPages(HANDOFF_BUFFER_BYTES);
    s_handoffBuffer = static_cast<uint8_t*>(ringPages);
    if (!s_handoffBuffer)
    {
        LOG_ERROR("GX: no memory for the command ring: commands run on the game's thread");
        return;
    }
    for (PlatformEvent** wakeEvent : { &s_renderThreadWakeEvent, &s_gameThreadWakeEvent }) *wakeEvent = new PlatformEvent;
    s_renderThreadLaunched = s_renderThreadWakeEvent != nullptr && s_gameThreadWakeEvent != nullptr;   // (both exist: true)
    // the renderer was set up on this thread: its context (OpenGL's) moves over to the
    // command thread
    const bool onlyWhenWanted = false;
    Gfx_ThreadDone(onlyWhenWanted);
    std::thread commandThread(RenderThreadLoop);
    commandThread.detach();
    LOG_INFO("GX: the GP runs on its own thread ({} MiB command ring)", HANDOFF_BUFFER_BYTES >> 20);
}

void GX_Init()
{
    std::memset(&g_gx, 0, sizeof g_gx);
    g_gx.bpMaskValue = 0xFFFFFF;
    s_unparsedBytes.reserve(1u << 20);
}
