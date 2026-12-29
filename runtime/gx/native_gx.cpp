// SPDX-License-Identifier: GPL-3.0-or-later
// (the native layer's state about the game's code is kept per program: game_addrs.h)
#define PPC_OVERRIDE_MODE PER_PROGRAM
// The native graphics layer, stage d (docs/fully-native.md 3, "GXDrawDone / tokens / FIFO
// management as host waits"): the GX library's functions that ask the GPU how far it has got,
// natively. Games wait for the GPU by calling them in a loop: GXGetGPStatus until the command
// processor is idle (Pokemon XD about 16 million times in a 30 s boot, Timesplitters: Future
// Perfect), GXReadDrawSync until the pixel engine's token is the one they sent (Paper Mario:
// The Thousand-Year Door). Each call read a hardware register through the game's code, and the
// loop kept a host core spinning while the graphics thread worked.
//
// Natively the answer is the same (the register handlers: gx_fifo.cpp CP_Read16 / PE_Read16,
// where the graphics thread has got to), but a call that comes right after one that saw the
// GPU behind, with the graphics thread still behind, is a game polling: it waits for the
// graphics thread to finish what it has been sent (the wait the game's loop was making) and
// answers from there, so the loop ends at its second turn. A single call (a game checking once
// a frame or per draw) never waits, so the CPU and the graphics thread keep overlapping
// (gx_fifo.cpp CP_Read16 says why that matters).
#include "gx_stats.h"
#include "../hw/hw.h"
#include "../game_addrs.h"
#include "../kernel/memory.h"
#include "../cpu/code_shape.h"
#include "../cpu/cpu.h"
#include "../log.h"

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <mutex>

std::unique_lock<std::mutex> GX_SyncGPUFor(GameWait why);   // gx_fifo.cpp
bool GX_GpBehind();                                          // gx_fifo.cpp: commands sent the graphics thread hasn't run

namespace {

// A call this soon after the last one is a polling loop's next turn (40 us: a loop's turn is
// well under that; a game checking once per frame or per draw is far apart)
uint64_t PollTicks() { return TB_FREQ / 25000; }

// (the mask of a bl in a code check: any call, its offset differs by game)
constexpr uint32_t kBlMask = 0xFC000003;

// Whether a guest address is reached without the MMU (the BAT-mapped areas: 0x8..., 0x9...,
// 0xC..., 0xD...). The games that page memory (Rogue Leader, Rebel Strike: tools/recomp.py
// needs_mmu) pass pointers into their virtual memory too, which only their generated code
// translates (ppc_mmu_ea, possibly through their own page-fault handler): a call with such a
// pointer runs the game's own function instead (Rogue Leader froze, its FIFO object at
// 7FE05D38 read as zeros here).
bool Direct(uint32_t a) { const uint32_t top = a >> 28; return top == 0x8 || top == 0x9 || top == 0xC || top == 0xD; }

// A word of the game's code, for the code checks: Rebel Strike runs its GX library from virtual
// memory (7F63...), whose pages never reach guest memory here (a plain read gave zeros, so every
// check said "not the SDK's"): those come from its program as built (Cpu_VirtualCode32)
uint32_t Code32(uint32_t a)
{
    uint32_t w;
    if (!Direct(a) && Cpu_VirtualCode32(a, w)) return w;
    return Read32(a);
}

// Places a native touches through the game's pointers, all looked up before it does anything
// (Cpu_MmuLookup: Direct ones as they are, a paging game's virtual ones where its page table has
// them now). When one isn't in memory (ok false) the call is the game's own function's: a page fault
// belongs in its code, not in the middle of a native, where the pager could put out a page
// already looked up or let another thread see the work half done.
struct Places
{
    const PPCContext& ctx;
    bool ok = true;
    uint32_t operator()(uint32_t a, uint32_t bytes, bool write)
    {
        uint32_t at = 0;
        ok = ok && Cpu_MmuLookup(ctx, a, bytes, write, at);
        return at;
    }
};

// CP status (0xCC000000): bit 0 over the high watermark, 1 under the low one, 2 read idle,
// 3 command idle, 4 a breakpoint hit
constexpr uint16_t kIdle = 0x0C;

uint64_t s_statusBusyAt = 0;   // when GXGetGPStatus last saw the GPU not idle (0: it was idle)
uint64_t s_tokenAt = 0;        // when GXReadDrawSync was last called
uint16_t s_lastToken = 0;      // ... and what it returned

} // namespace

// GXGetGPStatus also keeps the status in the library's own state (__GXData->cpStatus, which
// other GX functions read): two lwz load __cpReg and __GXData (each from r13 or r2, as the
// game's compiler placed them, into r8 and r9 either way round: the GameCube SDK's builds load
// __cpReg into r9, the Wii SDK's into r8); then lhz r0,0(cpReg); stw r0,OFF(gxData); ... Read
// from the game's function once; another shape keeps the game's own
struct GpStatusShadow
{
    bool scanned = false, ok = false;
    int dataBase = 0;      // r13 or r2
    int32_t dataPtr = 0;   // __GXData's pointer, from that register
    int32_t field = 0;     // cpStatus in it
};
static GpStatusShadow s_shadow;
static void ScanGetGPStatus(uint32_t f)
{
    s_shadow.scanned = true;
    const uint32_t w[4] = { Code32(f), Code32(f + 4), Code32(f + 8), Code32(f + 12) };
    const auto rd = [](uint32_t x) { return (int)((x >> 21) & 31); };   // (the target register)
    const auto ra = [](uint32_t x) { return (int)((x >> 16) & 31); };   // (the base register)
    // (lwz r8/r9 from r13 or r2, twice; lhz r0,0(cpReg); stw r0,d(gxData))
    bool ok = (w[2] & 0xFFE0FFFF) == 0xA0000000 && (w[3] & 0xFFE00000) == 0x90000000 && rd(w[2]) == 0 && rd(w[3]) == 0;
    int dataLoad = -1;
    for (int i = 0; i < 2 && ok; i++)
    {
        ok = (w[i] >> 26) == 32 && (rd(w[i]) == 8 || rd(w[i]) == 9) && (ra(w[i]) == 13 || ra(w[i]) == 2);
        if (rd(w[i]) == ra(w[3])) dataLoad = i;
    }
    ok = ok && rd(w[0]) != rd(w[1]) && dataLoad >= 0 && ra(w[2]) == rd(w[1 - dataLoad]);
    if (!ok)
    {
        LOG_INFO("native GX: GXGetGPStatus stays the game's (not the SDK's at {:08x})", f);
        return;
    }
    s_shadow.dataBase = ra(w[dataLoad]);
    s_shadow.dataPtr = (int16_t)(w[dataLoad] & 0xFFFF);
    s_shadow.field = (int16_t)(w[3] & 0xFFFF);
    s_shadow.ok = true;
    LOG_INFO("native GX: GXGetGPStatus natively (its status kept at r{}{:+} -> +{:x})", s_shadow.dataBase, s_shadow.dataPtr,
             s_shadow.field);
}

// void GXGetGPStatus(GXBool* overhi, GXBool* underlow, GXBool* readIdle, GXBool* cmdIdle, GXBool* brkpt)
PPC_OVERRIDE(GXGetGPStatus)
{
    if (!s_shadow.scanned) ScanGetGPStatus(GameAddr(GA::GXGetGPStatus));
    // (Rogue Leader passes pointers into its virtual memory: its stack. It called this some
    // 65,000 times in 45 s)
    Places place{ ctx };
    uint32_t out[5];
    for (int i = 0; i < 5; i++) out[i] = place((uint32_t)ctx.r[3 + i], 1, true);
    if (!s_shadow.ok || !place.ok)
    {
        PPC_ORIGINAL(GXGetGPStatus);
        return;
    }
    const uint64_t now = Timebase_Now();
    // (polling: the last call saw it busy a moment ago and the graphics thread is still behind)
    if (s_statusBusyAt && now - s_statusBusyAt < PollTicks() && GX_GpBehind()) GX_SyncGPUFor(GameWait::GfxStatus);
    const uint16_t st = CP_Read16(0x00);
    s_statusBusyAt = (st & kIdle) == kIdle ? 0 : now;
    Write32(Read32((uint32_t)ctx.r[s_shadow.dataBase] + s_shadow.dataPtr) + s_shadow.field, st);   // (__GXData->cpStatus)
    for (int i = 0; i < 5; i++)
        Write8(out[i], (uint8_t)((st >> i) & 1));
}

// u16 GXReadDrawSync(void): the pixel engine's last token. Called again at once with the
// token unchanged and the graphics thread behind: a game waiting for its token
PPC_OVERRIDE(GXReadDrawSync)
{
    const uint64_t now = Timebase_Now();
    uint16_t token = PE_Read16(0x0E);
    if (s_tokenAt && now - s_tokenAt < PollTicks() && token == s_lastToken && GX_GpBehind())
    {
        GX_SyncGPUFor(GameWait::GfxStatus);
        token = PE_Read16(0x0E);
    }
    s_tokenAt = now;
    s_lastToken = token;
    ctx.r[3] = token;
}

// ---- GXClearGPMetric(void): the GP's performance counters cleared, __cpReg[2] = 4 (the CP's
// clear register, 0xCC004: bit 2 clears the metrics). Thousand-Year Door calls it every frame
// (57 command-processor writes a second). Its code is checked (cpu/code_shape.h; __cpReg's
// small-data offset varies); done natively only
// while that small-data word holds the CP's register base, as GXInit sets it (so a lookalike
// that stores 4 somewhere else stays the game's code).
namespace {
constexpr CodeShape kClearGPMetric(4, "0h", 0xe47935cb3e778224, 0xb3882837a8000c50);
int s_clearMetric = -1;   // -1: not checked yet; 0: not the SDK's code; 1: it is
int32_t s_clearMetricReg = 0;   // the small-data offset of __cpReg
}

PPC_OVERRIDE(GXClearGPMetric)
{
    if (s_clearMetric < 0)
    {
        const uint32_t f = GameAddr(GA::GXClearGPMetric);
        s_clearMetric = CodeIs(f, kClearGPMetric);
        s_clearMetricReg = (int16_t)(Read32(f) & 0xFFFF);
        LOG_INFO("native GX: GXClearGPMetric {}", s_clearMetric ? "natively" : "stays the game's (not the SDK's code)");
    }
    if (!s_clearMetric || Read32((uint32_t)ctx.r[13] + s_clearMetricReg) != 0xCC000000)
    {
        PPC_ORIGINAL(GXClearGPMetric);
        return;
    }
    CP_Write16(0x04, 4);   // (the same write the game's sth makes, without the MMIO path)
    ctx.r[3] = 0xCC000000; // (what the game's code leaves in r3 and r0)
    ctx.r[0] = 4;
}

// ---- The GX library's performance counter readers (GXPerf.c): GXReadPixMetric (the pixel engine's
// six counters, PE 0x18-0x2E), GXReadMemMetric (the memory interface's ten, MI 0x32-0x58) and
// GXReadVCacheMetric (the vertex cache's three, CP 0x50-0x5A). Each counter is two 16-bit
// registers, read high, low, high again until the high half holds still. Batman Begins reads all
// of them every frame (some 1,500 register reads a second), TimeSplitters Future Perfect the pixel
// ones (439). Natively the same registers are read from the runtime's devices and the same values
// stored. Their code is the same in both (named by it: tools/sdk_libs.py EXACT): checked by
// hash, the small-data offset of the register base masked, and done natively only while that
// small-data word holds the device's base (so another function with the same code stays the game's).
namespace {
constexpr CodeShape kReadPixMetric(78, "0h 13h 26h 39h 52h 65h", 0x52a4955f713a2c0e, 0x414827efcf904815);
constexpr CodeShape kReadMemMetric(133,
    "7h 19h 31h 43h 55h 67h 79h 91h 103h 115h", 0xe8c330f09ca83e6a, 0x421ca7de24399624);
constexpr CodeShape kReadVCacheMetric(37, "0h 12h 24h", 0xc51e6cce1ad717af, 0xc60d080ce43dcb8f);

// One reader's check, once: its words, and the small-data offset of its register base (word sdaAt)
struct MetricFn
{
    int state = -1;   // -1: not checked; 0: not the SDK's code; 1: it is
    int32_t base = 0;
};
MetricFn s_pixMetric, s_memMetric, s_vcMetric;

bool MetricReady(MetricFn& m, PPCContext& ctx, uint32_t f, const CodeShape& code, uint32_t sdaAt,
                 uint32_t want, const char* name)
{
    if (m.state < 0)
    {
        m.state = f != 0 && CodeIs(f, code);
        if (m.state) m.base = (int16_t)(Read32(f + 4 * sdaAt) & 0xFFFF);
        LOG_INFO("native GX: {} {}", name, m.state ? "natively" : "stays the game's (not the SDK's code)");
    }
    return m.state && Read32((uint32_t)ctx.r[13] + m.base) == want;
}

// A 32-bit counter of two 16-bit registers, as the SDK reads it (the high half again until it
// holds still: it ticks over between the two reads otherwise)
uint32_t Counter(uint16_t (*rd)(uint32_t), uint32_t hiOff, uint32_t loOff)
{
    uint16_t hi = rd(hiOff), lo, again;
    while (true)
    {
        lo = rd(loOff);
        again = rd(hiOff);
        if (again == hi) break;
        hi = again;
    }
    return ((uint32_t)hi << 16) | lo;
}
}

// void GXReadPixMetric(u32* top_in, u32* top_out, u32* bot_in, u32* bot_out, u32* clr_in, u32* copy_clks):
// the first five counted in quads (x4), the copy clocks as they are
PPC_OVERRIDE(GXReadPixMetric)
{
    if (!MetricReady(s_pixMetric, ctx, GameAddr(GA::GXReadPixMetric), kReadPixMetric, 0,
                     0xCC001000, "GXReadPixMetric"))
    {
        PPC_ORIGINAL(GXReadPixMetric);
        return;
    }
    for (uint32_t i = 0; i < 6; i++)
    {
        const uint32_t v = Counter(PE_Read16, 0x1A + 4 * i, 0x18 + 4 * i);
        Write32((uint32_t)ctx.r[3 + i], i < 5 ? v * 4 : v);
    }
}

// void GXReadMemMetric(u32* cp_req, u32* tc_req, u32* cpu_rd_req, u32* cpu_wr_req, u32* dsp_req,
//                      u32* io_req, u32* vi_req, u32* pe_req, u32* rf_req, u32* fi_req):
// the last two pointers on the caller's stack (8 and 12 past its stack pointer)
PPC_OVERRIDE(GXReadMemMetric)
{
    if (!MetricReady(s_memMetric, ctx, GameAddr(GA::GXReadMemMetric), kReadMemMetric, 7,
                     0xCC004000, "GXReadMemMetric"))
    {
        PPC_ORIGINAL(GXReadMemMetric);
        return;
    }
    const uint32_t sp = (uint32_t)ctx.r[1];
    for (uint32_t i = 0; i < 10; i++)
    {
        const uint32_t out = i < 8 ? (uint32_t)ctx.r[3 + i] : Read32(sp + 8 + 4 * (i - 8));
        Write32(out, Counter(MI_Read16, 0x32 + 4 * i, 0x34 + 4 * i));
    }
}

// void GXReadVCacheMetric(u32* check, u32* miss, u32* stall)
PPC_OVERRIDE(GXReadVCacheMetric)
{
    if (!MetricReady(s_vcMetric, ctx, GameAddr(GA::GXReadVCacheMetric), kReadVCacheMetric, 0, 0xCC000000, "GXReadVCacheMetric"))
    {
        PPC_ORIGINAL(GXReadVCacheMetric);
        return;
    }
    for (uint32_t i = 0; i < 3; i++) Write32((uint32_t)ctx.r[3 + i], Counter(CP_Read16, 0x52 + 4 * i, 0x50 + 4 * i));
}

// void GXClearMemMetric(void): the memory interface's ten counters zeroed (both halves, in the
// SDK's order: its sth words' offsets, read from the checked function)
namespace {
constexpr CodeShape kClearMemMetric(42,
    "0h 3h 5h 7h 9h 11h 13h 15h 17h 19h 21h 23h 25h 27h 29h 31h 33h 35h 37h 39h", 0x2a6af3f0ef458557, 0x0d741fb0c9c4beb0);
MetricFn s_memClear;
}

PPC_OVERRIDE(GXClearMemMetric)
{
    if (!MetricReady(s_memClear, ctx, GameAddr(GA::GXClearMemMetric), kClearMemMetric, 0,
                     0xCC004000, "GXClearMemMetric"))
    {
        PPC_ORIGINAL(GXClearMemMetric);
        return;
    }
    const uint32_t f = GameAddr(GA::GXClearMemMetric);
    for (uint32_t i = 0; i < kClearMemMetric.words; i++)
    {
        const uint32_t w = Read32(f + 4 * i);
        if ((w & 0xFFFF0000) == 0xB0030000) MI_Write16(w & 0xFFFF, 0);   // (sth r0,off(r3))
    }
    ctx.r[0] = 0;
    ctx.r[3] = 0xCC004000;   // (what the game's code leaves in r0 and r3)
}

// void GXReadGPMetric(u32* cnt0, u32* cnt1): the GP's two selected performance counters, from the
// CP's four counter registers (0x40-0x4E, each read as the others) and the selections GXSetGPMetric
// keeps in __GXData (perf0, perf1: read from the code's own loads). cnt0: the clipping ratio
// (counter 1 x 1000 / counter 0) for perf0 10, counter 0 for the others up to 34, else 0. cnt1:
// what the code's jump table sends perf1 to (a sum of counters 2 and 3 or one of them, or 0),
// told apart by the case's place in the function. Batman Begins every frame.
namespace {
constexpr CodeShape kReadGPMetric(106, "0h 41h 64h 68-69h", 0xee9dcdf1cea4ec43, 0xc99e1663d17174c1);
MetricFn s_gpMetric;
int32_t s_gpGxData = 0;   // __GXData's small-data offset
uint32_t s_gpPerf0 = 0, s_gpPerf1 = 0, s_gpTable = 0;
}

PPC_OVERRIDE(GXReadGPMetric)
{
    const uint32_t f = GameAddr(GA::GXReadGPMetric);
    if (!MetricReady(s_gpMetric, ctx, f, kReadGPMetric, 0, 0xCC000000, "GXReadGPMetric"))
    {
        PPC_ORIGINAL(GXReadGPMetric);
        return;
    }
    if (!s_gpTable)
    {
        s_gpGxData = (int16_t)(Read32(f + 4 * 41) & 0xFFFF);   // lwz r5,__GXData(r13)
        s_gpPerf0 = Read32(f + 4 * 42) & 0xFFFF;                // lwz r0,perf0(r5)
        s_gpPerf1 = Read32(f + 4 * 65) & 0xFFFF;                // lwz r0,perf1(r3)
        s_gpTable = (Read32(f + 4 * 68) << 16) + (uint32_t)(int16_t)(Read32(f + 4 * 69) & 0xFFFF);
    }
    const uint32_t c0 = Counter(CP_Read16, 0x42, 0x40), c1 = Counter(CP_Read16, 0x46, 0x44);
    const uint32_t c2 = Counter(CP_Read16, 0x4A, 0x48), c3 = Counter(CP_Read16, 0x4E, 0x4C);
    const uint32_t gx = Read32((uint32_t)ctx.r[13] + s_gpGxData);
    const int32_t perf0 = (int32_t)Read32(gx + s_gpPerf0);
    // (divwu by 0 gives 0 here; the PowerPC's result is undefined)
    const uint32_t v0 = perf0 == 10 ? (c0 ? c1 * 1000 / c0 : 0) : (perf0 >= 0 && perf0 < 35) ? c0 : 0;
    Write32((uint32_t)ctx.r[3], v0);
    const uint32_t perf1 = Read32(gx + s_gpPerf1);
    uint32_t v1 = 0;
    if (perf1 <= 22)
    {
        switch ((Read32(s_gpTable + 4 * perf1) - f) / 4)   // (the case's word in the function)
        {
        case 74: v1 = c3 * 4; break;
        case 77: v1 = c2 + c3 * 2; break;
        case 81: v1 = c2 * 3 + c3 * 4; break;
        case 86: v1 = c2 * 5 + c3 * 6; break;
        case 91: v1 = c2 * 7 + c3 * 8; break;
        case 96: v1 = c3; break;
        case 98: v1 = c2; break;
        default: v1 = 0; break;   // (100: 0)
        }
    }
    Write32((uint32_t)ctx.r[4], v1);
}

// ---- void GXSetGPMetric(GXPerf0 perf0, GXPerf1 perf1) (GXPerf.c): the GP's two performance
// counters selected. First the counters the last selection set up are switched off (by the
// selection __GXData keeps: perf0 0-10 and 34 an XF register 6 = 0, 11-26 BP 0x23000000, 27-33
// BP 0x24000000; perf1 0-8 and 21 BP 0x67000000, 9-16 the vertex cache's select (__GXData's
// perfSel bits 4-7) cleared and sent to the CP through the pipe, 17-20 the CP's PERF_SELECT
// register (0xCC006) = 0), then the new pair is stored and each one's case of a jump table sends
// its own command (an XF register 6 value, a BP register, the vertex cache select, or PERF_SELECT
// 2-5), and __GXData's bpSentNot (+2) is cleared. Batman Begins calls it every frame (its
// PERF_SELECT writes were the last command-processor writes through its code: some 22 a second).
// Natively the same bytes go into the gather pipe in the same order (GX_PipeTake first: what the
// game has staged comes before them), the same register writes and the same __GXData stores.
// The GameCube SDK build Batman Begins, Pokemon XD, Thousand-Year Door, Chibi-Robo, Sonic
// Heroes, TimeSplitters Future Perfect, the TMNT games, Call of Duty 1 and 2, Need for Speed Most
// Wanted and Spider-Man 2 share (530 words; named by its code: tools/sdk_libs.py EXACT): checked
// by hash, with __GXData's small-data base and offset (r13 or r2 by game: the same in all
// five loads), __cpReg's small-data offset and the jump tables' addresses masked. Each jump
// table entry must land on one of the function's own case blocks (MetricBlockAt); each case's
// command is read from the checked words. Done natively only while __cpReg holds the CP's base
// and __GXData is reached without the MMU; another build keeps the game's own.
namespace {
constexpr CodeShape kSetGPMetric(530,
    "0s 33s 65h 68s 73-74h 335s 340-341h 511h 515h 519h 523h 526s", 0x4ef71e6e8d7570f7, 0x75b7bbe373c2516a);
// (the words that load __GXData: lwz rD,gxData(r13 or r2); and __cpReg: lwz rD,cpReg(r13))
constexpr uint32_t kSetMetricGxData[] = { 0, 33, 68, 335, 526 };
constexpr uint32_t kSetMetricCpReg[] = { 65, 511, 515, 519, 523 };
// (the words of each jump table's address: lis, addi)
constexpr uint32_t kSetMetricTable0 = 73, kSetMetricTable1 = 340;
// (__GXData's fields, in the checked words: perf0 +0x59C, perf1 +0x5A0, perfSel +0x5A4, bpSentNot +2)
constexpr uint32_t kGdPerf0 = 0x59C, kGdPerf1 = 0x5A0, kGdPerfSel = 0x5A4;

// One case of the function: the command it sends
enum class MetricOp : uint8_t
{
    None,    // nothing (the switch's end)
    Xf,      // XF register 6 = value: 0x10, 0x00001006, value
    Bp,      // a BP register: 0x61, value
    VcSel,   // perfSel bits 4-7 = value, then the CP's vertex cache select: 0x08, 0x20, perfSel
    Cp,      // the CP's PERF_SELECT register (0xCC006) = value
};
struct MetricCase
{
    MetricOp op = MetricOp::None;
    uint32_t value = 0;
};

// The case blocks each switch's jump table may land on, by word index in the function, and what
// kind of block starts there (the words themselves are checked, so a block's kind is fixed)
// (the new perf0: 12 XF blocks of 8 words from word 79, 23 BP blocks of 7 from 175, the end at 335)
// (the new perf1: 10 BP blocks of 7 from 346, 7 select blocks of 12 from 416 and one of 11 at
// 500, 4 PERF_SELECT blocks of 4 from 511, the end at 526)
bool MetricBlockAt(int which, uint32_t word, MetricOp& op)
{
    const auto run = [&](uint32_t first, uint32_t size, uint32_t count, MetricOp kind) {
        if (word < first || (word - first) % size || (word - first) / size >= count) return false;
        op = kind;
        return true;
    };
    if (which == 0)
    {
        if (word == 335) { op = MetricOp::None; return true; }
        return run(79, 8, 12, MetricOp::Xf) || run(175, 7, 23, MetricOp::Bp);
    }
    if (word == 526) { op = MetricOp::None; return true; }
    if (word == 500) { op = MetricOp::VcSel; return true; }
    return run(346, 7, 10, MetricOp::Bp) || run(416, 12, 7, MetricOp::VcSel) || run(511, 4, 4, MetricOp::Cp);
}

// A case block's value, from the checked words of the function at f (all signed 16-bit
// immediates, as addi gives them)
uint32_t MetricCaseValue(uint32_t f, MetricOp op, uint32_t word)
{
    const auto simm = [f](uint32_t i) { return (uint32_t)(int32_t)(int16_t)(Read32(f + 4 * i) & 0xFFFF); };
    switch (op)
    {
    case MetricOp::Xf: return simm(word + 4);                                          // (li r0,value)
    case MetricOp::Bp: return ((Read32(f + 4 * (word + 2)) & 0xFFFF) << 16) + simm(word + 4);   // (lis r3,hi; addi r0,r3,lo)
    case MetricOp::VcSel: return simm(word + 1);                                       // (li r0 / r5,value)
    case MetricOp::Cp: return simm(word + 1);                                          // (li r0,value)
    default: return 0;
    }
}

struct SetMetricFn
{
    int state = -1;            // -1: not checked yet; 0: not the SDK's code; 1: it is
    int gxBase = 13;           // __GXData's small-data base register (r13 or r2)
    int32_t gxData = 0;        // ... and its offset
    int32_t cpReg = 0;         // __cpReg's small-data offset (r13)
    MetricCase perf0[36], perf1[23];   // each selection's case, from the jump tables
};
SetMetricFn s_setMetric;

void CheckSetGPMetric(uint32_t f)
{
    SetMetricFn& m = s_setMetric;
    m.state = f != 0 && CodeIs(f, kSetGPMetric);
    if (m.state)
    {
        // (the five __GXData loads: r13 or r2, all with the same base and offset)
        const uint32_t g = Read32(f);
        m.gxBase = (int)((g >> 16) & 31);
        m.gxData = (int16_t)(g & 0xFFFF);
        for (uint32_t i : kSetMetricGxData)
            if ((Read32(f + 4 * i) & 0x001FFFFF) != (g & 0x001FFFFF)) m.state = 0;
        if (m.gxBase != 13 && m.gxBase != 2) m.state = 0;
        // (the five __cpReg loads: the same offset)
        m.cpReg = (int16_t)(Read32(f + 4 * kSetMetricCpReg[0]) & 0xFFFF);
        for (uint32_t i : kSetMetricCpReg)
            if ((int16_t)(Read32(f + 4 * i) & 0xFFFF) != m.cpReg) m.state = 0;
    }
    // each jump table entry: one of the function's own case blocks
    for (int which = 0; which < 2 && m.state; which++)
    {
        const uint32_t at = which ? kSetMetricTable1 : kSetMetricTable0;
        const uint32_t table = ((Read32(f + 4 * at) & 0xFFFF) << 16) + (uint32_t)(int16_t)(Read32(f + 4 * (at + 1)) & 0xFFFF);
        MetricCase* cases = which ? m.perf1 : m.perf0;
        const uint32_t n = which ? 23 : 36;
        for (uint32_t k = 0; k < n && m.state; k++)
        {
            const uint32_t target = Read32(table + 4 * k);
            MetricOp op;
            if (target < f || (target - f) % 4 || !MetricBlockAt(which, (target - f) / 4, op))
            {
                m.state = 0;
                break;
            }
            cases[k] = { op, MetricCaseValue(f, op, (target - f) / 4) };
        }
    }
    LOG_INFO("native GX: GXSetGPMetric {}", m.state ? "natively" : "stays the game's (not the SDK's code)");
}

// One case's command, as the game's stores make it
void SendMetricCase(const MetricCase& c, uint32_t gx)
{
    switch (c.op)
    {
    case MetricOp::Xf:
        GPFifo_Write8(0x10);
        GPFifo_Write32(0x1006);
        GPFifo_Write32(c.value);
        break;
    case MetricOp::Bp:
        GPFifo_Write8(0x61);
        GPFifo_Write32(c.value);
        break;
    case MetricOp::VcSel:
    {
        // (rlwimi sel,value,4,24,27: bits 4-7 of perfSel)
        const uint32_t sel = (Read32(gx + kGdPerfSel) & ~0xF0u) | ((c.value << 4) & 0xF0u);
        Write32(gx + kGdPerfSel, sel);
        GPFifo_Write8(0x08);
        GPFifo_Write8(0x20);
        GPFifo_Write32(sel);
        break;
    }
    case MetricOp::Cp:
        CP_Write16(0x06, (uint16_t)c.value);
        break;
    default:
        break;
    }
}
} // namespace

PPC_OVERRIDE(GXSetGPMetric)
{
    if (s_setMetric.state < 0) CheckSetGPMetric(GameAddr(GA::GXSetGPMetric));
    const SetMetricFn& m = s_setMetric;
    const uint32_t gx = m.state ? Read32((uint32_t)ctx.r[m.gxBase] + m.gxData) : 0;
    if (!m.state || Read32((uint32_t)ctx.r[13] + m.cpReg) != 0xCC000000 || !Direct(gx))
    {
        PPC_ORIGINAL(GXSetGPMetric);
        return;
    }
    GX_PipeTake();   // (what the game has staged goes first, as its own stores would follow it)
    // the last selection's counters off (its signed compares, as the code makes them)
    const int32_t old0 = (int32_t)Read32(gx + kGdPerf0);
    if ((old0 >= 0 && old0 <= 10) || old0 == 34) SendMetricCase({ MetricOp::Xf, 0 }, gx);
    else if (old0 >= 11 && old0 <= 26) SendMetricCase({ MetricOp::Bp, 0x23000000 }, gx);
    else if (old0 >= 27 && old0 <= 33) SendMetricCase({ MetricOp::Bp, 0x24000000 }, gx);
    const int32_t old1 = (int32_t)Read32(gx + kGdPerf1);
    if ((old1 >= 0 && old1 <= 8) || old1 == 21) SendMetricCase({ MetricOp::Bp, 0x67000000 }, gx);
    else if (old1 >= 9 && old1 <= 16) SendMetricCase({ MetricOp::VcSel, 0 }, gx);
    else if (old1 >= 17 && old1 <= 20) SendMetricCase({ MetricOp::Cp, 0 }, gx);
    // the new pair stored, each one's case (unsigned compares: anything past the table sends nothing)
    const uint32_t perf0 = (uint32_t)ctx.r[3], perf1 = (uint32_t)ctx.r[4];
    Write32(gx + kGdPerf0, perf0);
    if (perf0 < 36) SendMetricCase(m.perf0[perf0], gx);
    Write32(gx + kGdPerf1, perf1);
    if (perf1 < 23) SendMetricCase(m.perf1[perf1], gx);
    Write16(gx + 2, 0);   // (bpSentNot)
    ctx.r[3] = gx;        // (what the game's code leaves in r3 and r0)
    ctx.r[0] = 0;
}

// ---- GXGetFifoPtrs(GXFifoObj* fifo, void** readPtr, void** writePtr): a FIFO's read and write
// pointers, brought up to date first when it is the CPU's (its write pointer, from the PI) or
// the GP's (its read pointer and read/write distance, from the CP), as the SDK does. Spider-Man
// 2, Timesplitters: Future Perfect and Star Fox Adventures call it in a loop until the GP has
// read up to the write pointer: a call right after one that found the GP's FIFO not drained,
// with the graphics thread still behind, waits for it, as GXGetGPStatus does.
// Its code is the same in every game seen (Spider-Man 2, Star Fox Adventures, Timesplitters,
// Call of Duty 2) but for the small-data offsets of CPUFifo, __piReg, GPFifo and __cpReg:
// checked by hash, those masked; another shape keeps the game's own.
namespace {
constexpr CodeShape kGetFifoPtrs(38, "0h 3h 8h 11h 17h", 0xdee5a346adabbf7f, 0x28dcb83396941136);
// (what varies, all small-data offsets: CPUFifo, __piReg, GPFifo, __cpReg twice)
struct
{
    bool scanned = false, ok = false;
    int32_t cpuFifo = 0, gpFifo = 0;   // the small-data words holding CPUFifo and GPFifo
} s_fifoPtrs;
uint64_t s_gpFifoBehindAt = 0;   // when the last call found the GP's FIFO not drained (0: drained)

void ScanGetFifoPtrs(uint32_t f)
{
    s_fifoPtrs.scanned = true;
    if (!CodeIs(f, kGetFifoPtrs, Code32))
    {
        LOG_INFO("native GX: GXGetFifoPtrs stays the game's (not the SDK's at {:08x})", f);
        return;
    }
    s_fifoPtrs.cpuFifo = (int16_t)(Code32(f) & 0xFFFF);
    s_fifoPtrs.gpFifo = (int16_t)(Code32(f + 4 * 8) & 0xFFFF);
    s_fifoPtrs.ok = true;
    LOG_INFO("native GX: GXGetFifoPtrs natively (CPUFifo r13{:+}, GPFifo r13{:+})", s_fifoPtrs.cpuFifo, s_fifoPtrs.gpFifo);
}
} // namespace

PPC_OVERRIDE(GXGetFifoPtrs)
{
    if (!s_fifoPtrs.scanned) ScanGetFifoPtrs(GameAddr(GA::GXGetFifoPtrs));
    // (Rogue Leader passes its FIFO object and the two outputs from its virtual memory)
    const uint32_t r13 = (uint32_t)ctx.r[13], fifo = (uint32_t)ctx.r[3];
    // GXFifoObj: +0x08 size, +0x14 read pointer, +0x18 write pointer, +0x1C count
    Places place{ ctx };
    const uint32_t size = place(fifo + 0x08, 4, false), rd = place(fifo + 0x14, 4, true), wr = place(fifo + 0x18, 4, true),
                   dist = place(fifo + 0x1C, 4, true), outRd = place((uint32_t)ctx.r[4], 4, true),
                   outWr = place((uint32_t)ctx.r[5], 4, true);
    if (!s_fifoPtrs.ok || !place.ok)
    {
        PPC_ORIGINAL(GXGetFifoPtrs);
        return;
    }
    if (fifo == Read32(r13 + s_fifoPtrs.cpuFifo))
        Write32(wr, (PI_Read32(0x14) & ~0x04000000u) + 0x80000000u);   // (the PI's write pointer, its wrap bit off)
    if (fifo == Read32(r13 + s_fifoPtrs.gpFifo))
    {
        const uint64_t now = Timebase_Now();
        if (s_gpFifoBehindAt && now - s_gpFifoBehindAt < PollTicks() && GX_GpBehind()) GX_SyncGPUFor(GameWait::GfxStatus);
        Write32(rd, (((uint32_t)CP_Read16(0x3A) << 16) | CP_Read16(0x38)) + 0x80000000u);   // (the CP's read pointer)
        const uint32_t count = ((uint32_t)CP_Read16(0x32) << 16) | CP_Read16(0x30);         // (its read/write distance)
        Write32(dist, count);
        s_gpFifoBehindAt = count ? now : 0;
    }
    else
    {
        int32_t count = (int32_t)(Read32(wr) - Read32(rd));
        if (count < 0) count += (int32_t)Read32(size);
        Write32(dist, (uint32_t)count);
    }
    Write32(outRd, Read32(rd));
    Write32(outWr, Read32(wr));
}

// ---- GXEnableBreakPt(void* bp) / GXDisableBreakPt(void): the command processor's FIFO
// breakpoint, which games with a frame queue in their FIFO move every frame (Excite Truck
// wrote the CP's control register some 32,000 times in a 45 s boot through them, Star Fox
// Adventures and Rebel Strike thousands). Their code differs by SDK build (helpers for the
// FIFO read enable or not, __GXData from r13 or r2), so they are named by what they do
// (tools/sdk_libs.py _breakpoints) and done here by what they do, as the SDK's GXFifo.c:
// enable: GP reads off; the breakpoint registers (CP 0x3C/0x3E) = bp; breakpoint and its
// interrupt on (control bits 1 and 5); __GXCurrentBP = bp; GP reads on. Disable: those two
// bits off, __GXCurrentBP = 0. __GXData->cpEnable (+8), the control register's shadow, is
// kept. What they keep where is read from the game's code: __GXData's word (the lwz rX,d(r13
// or r2) whose rX is then read at +8) and __GXCurrentBP (the one stw rY,d(r13)).
namespace {
struct BreakPtVars
{
    bool scanned = false, ok = false;
    int dataBase = 13;      // the register __GXData's word is addressed from (r13 or r2)
    int32_t dataPtr = 0;    // its offset
    int32_t current = 0;    // __GXCurrentBP's offset from r13
};
BreakPtVars s_bpEnable, s_bpDisable;

void ScanBreakPt(BreakPtVars& v, uint32_t f, const char* name)
{
    v.scanned = true;
    int found = 0, stores = 0;
    int reg[32] = {};          // (rX loaded from small data: 1 + its index in dataOff)
    int32_t dataOff[32] = {};
    int dataBase[32] = {};
    for (uint32_t a = f; a < f + 4 * 64; a += 4)
    {
        const uint32_t w = Code32(a);
        if (w == 0x4E800020) break;
        const uint32_t op = w >> 26, rd = (w >> 21) & 31, ra = (w >> 16) & 31;
        const int16_t d = (int16_t)(w & 0xFFFF);
        if (op == 32 && (ra == 13 || ra == 2))   // lwz rD,d(r13|r2)
        {
            reg[rd] = 1;
            dataOff[rd] = d;
            dataBase[rd] = (int)ra;
            continue;
        }
        if ((op == 32 || op == 33) && d == 8 && reg[ra] && !found)   // lwz/lwzu rD,8(rX): __GXData->cpEnable
        {
            v.dataBase = dataBase[ra];
            v.dataPtr = dataOff[ra];
            found = 1;
        }
        if (op == 36 && ra == 13)   // stw rY,d(r13): __GXCurrentBP
        {
            v.current = d;
            stores++;
        }
        if (op == 32 || op == 33 || op == 14 || op == 31) reg[rd] = 0;   // (rD overwritten)
    }
    v.ok = found && stores == 1;
    LOG_INFO("native GX: {} {}", name, v.ok ? "natively" : "stays the game's (its variables not found)");
}

uint32_t GXData(PPCContext& ctx, const BreakPtVars& v) { return Read32((uint32_t)ctx.r[v.dataBase] + v.dataPtr); }
} // namespace

PPC_OVERRIDE(GXEnableBreakPt)
{
    if (!s_bpEnable.scanned) ScanBreakPt(s_bpEnable, GameAddr(GA::GXEnableBreakPt), "GXEnableBreakPt");
    if (!s_bpEnable.ok)
    {
        PPC_ORIGINAL(GXEnableBreakPt);
        return;
    }
    const uint32_t bp = (uint32_t)ctx.r[3], gd = GXData(ctx, s_bpEnable);
    uint32_t en = Read32(gd + 8) & ~1u;   // (GP reads off while it moves)
    CP_Write16(0x02, (uint16_t)en);
    CP_Write16(0x3C, (uint16_t)bp);
    CP_Write16(0x3E, (uint16_t)((bp >> 16) & 0x3FFF));
    en |= 0x22;                            // (breakpoint and its interrupt on)
    CP_Write16(0x02, (uint16_t)en);
    Write32((uint32_t)ctx.r[13] + s_bpEnable.current, bp);
    en |= 1;                               // (GP reads on again)
    CP_Write16(0x02, (uint16_t)en);
    Write32(gd + 8, en);
}

PPC_OVERRIDE(GXDisableBreakPt)
{
    if (!s_bpDisable.scanned) ScanBreakPt(s_bpDisable, GameAddr(GA::GXDisableBreakPt), "GXDisableBreakPt");
    if (!s_bpDisable.ok)
    {
        PPC_ORIGINAL(GXDisableBreakPt);
        return;
    }
    const uint32_t gd = GXData(ctx, s_bpDisable);
    const uint32_t en = Read32(gd + 8) & ~0x22u;
    Write32(gd + 8, en);
    CP_Write16(0x02, (uint16_t)en);
    Write32((uint32_t)ctx.r[13] + s_bpDisable.current, 0);
}

// ---- GXSetGPFifo(GXFifoObj* fifo): the FIFO the GP reads, as the GameCube SDK's GXFifo.c does
// it: GP reads off (__GXFifoReadDisable) and the watermark interrupts off
// (__GXWriteFifoIntEnable(0, 0)); GPFifo = fifo; the command processor's FIFO registers from
// the object (base 0x20, end 0x24, read/write distance 0x30, write pointer 0x34, read pointer
// 0x38, high and low watermarks 0x28/0x2C: the low halves, then the high ones, in the SDK's
// order); then linked (CPUFifo == GPFifo: CPGPLinked = 1, overflow interrupt on, __GXFifoLink(1))
// or not (all off, unlinked); __GXWriteFifoIntReset(1, 1); GP reads on. Pokemon XD calls it for
// every display list it records (some 8,000 times in a 45 s boot, about 65,000 control register
// writes through the game's code) and its build also writes the control register once with the
// breakpoint bits off and once back, before the reset: done here too (kSetGPFifoXD). The two
// builds are checked by hash (the same in Batman Begins, Batman: Dark Tomorrow, Call of
// Duty, Enter the Matrix, Sonic Heroes, Spider-Man 2, Rebel Strike, TTYD, TMNT 2, the Zelda
// Ocarina multi pack; and Pokemon XD's, which Call of Duty 2's all 15 programs share with __GXData
// in r13's small data instead of r2's: it calls it some 6-10 times a second, each about 20 CP
// register writes through its code); the variables are read from the code at the words
// that use them (GPFifo 12, CPUFifo 63, CPGPLinked 68), __GXData from the first helper the
// function calls (word 8) or, in XD's, from word 82.
namespace {
constexpr CodeShape kSetGPFifo(94,
    "6b 8b 11b 12-13h 17h 20h 23h 26h 29h 32h 35h 39h 43h 47h 51h 55h 59h 62x 63-64h 68h 71b 73b 76h 79b 81b "
    "84-85b 87b 90-92u", 0x71409d541c838d9d, 0xf0089480357d4e72);
constexpr CodeShape kSetGPFifoXD(104,
    "6b 8b 11b 12-13h 17h 20h 23h 26h 29h 32h 35h 39h 43h 47h 51h 55h 59h 62b 63-64h 68h 71b 73b 76h 79b 81b 82s "
    "84h 92h 94-95b 97b 100-102u", 0xcbac5d5357c3a6df, 0xce592c8ba1ca8045);

// (In these four the last three words before the blr, lwz r0 / addi r1 / mtlr, come in either
// order: the older SDK builds schedule them otherwise.)

uint32_t BranchTarget(uint32_t a)
{
    const uint32_t w = Code32(a);
    int32_t li = (int32_t)(w & 0x03FFFFFC);
    if (li & 0x02000000) li -= 0x04000000;
    return a + (uint32_t)li;
}

struct
{
    bool scanned = false, ok = false, xd = false;
    int dataBase = 13;
    int32_t dataPtr = 0, gpFifo = 0, cpuFifo = 0, linked = 0;
} s_gpf;

int16_t Sda(uint32_t a) { return (int16_t)(Code32(a) & 0xFFFF); }

// (an address built by lis at hi and addi at lo)
uint32_t LisAddi(uint32_t hi, uint32_t lo) { return (Code32(hi) << 16) + (uint32_t)(int32_t)(int16_t)(Code32(lo) & 0xFFFF); }

// Whether every listed word of f has the same small-data offset as the first
bool SameSda(uint32_t f, std::initializer_list<uint32_t> words)
{
    const int16_t d = Sda(f + 4 * *words.begin());
    for (uint32_t i : words)
        if (Sda(f + 4 * i) != d) return false;
    return true;
}

void ScanSetGPFifo(uint32_t f)
{
    s_gpf.scanned = true;
    // (XD's build loads __GXData from r2 at word 82; Call of Duty 2's, the same code otherwise,
    // from r13: either, the base read from that word below)
    const uint32_t gxDataBase = (Code32(f + 4 * 82) >> 16) & 31;
    s_gpf.xd = (gxDataBase == 13 || gxDataBase == 2) && CodeIs(f, kSetGPFifoXD, Code32);
    // (word 62: PPCSync called, or in the older builds inlined as a sync)
    const uint32_t sync = Code32(f + 4 * 62);
    if (!s_gpf.xd && ((sync != 0x7C0004AC && (sync & kBlMask) != 0x48000001) || !CodeIs(f, kSetGPFifo, Code32)))
    {
        LOG_INFO("native GX: GXSetGPFifo stays the game's (not the GameCube SDK's)");
        return;
    }
    s_gpf.gpFifo = Sda(f + 4 * 12);
    s_gpf.cpuFifo = Sda(f + 4 * 63);
    s_gpf.linked = Sda(f + 4 * 68);
    // __GXData: lwz rX,d(r13|r2) at word 82 (XD's) or as the read-disable helper's first word
    const uint32_t at = s_gpf.xd ? f + 4 * 82 : BranchTarget(f + 4 * 8);
    const uint32_t w = Code32(at);
    if (w >> 26 != 32 || (((w >> 16) & 31) != 13 && ((w >> 16) & 31) != 2))
    {
        LOG_INFO("native GX: GXSetGPFifo stays the game's (__GXData not found)");
        return;
    }
    s_gpf.dataBase = (int)((w >> 16) & 31);
    s_gpf.dataPtr = (int16_t)(w & 0xFFFF);
    s_gpf.ok = true;
    LOG_INFO("native GX: GXSetGPFifo natively{}", s_gpf.xd ? " (with the breakpoint toggle)" : "");
}
} // namespace

PPC_OVERRIDE(GXSetGPFifo)
{
    if (!s_gpf.scanned) ScanSetGPFifo(GameAddr(GA::GXSetGPFifo));
    if (!s_gpf.ok || !Direct((uint32_t)ctx.r[3]))
    {
        PPC_ORIGINAL(GXSetGPFifo);
        return;
    }
    const uint32_t r13 = (uint32_t)ctx.r[13], fifo = (uint32_t)ctx.r[3];
    const uint32_t gd = Read32((uint32_t)ctx.r[s_gpf.dataBase] + s_gpf.dataPtr);
    uint32_t en = Read32(gd + 8);
    auto ctrl = [&](uint32_t v) { en = v; Write32(gd + 8, en); CP_Write16(0x02, (uint16_t)en); };
    ctrl(en & ~1u);       // (GP reads off)
    ctrl(en & ~0x0Cu);    // (watermark interrupts off)
    Write32(r13 + s_gpf.gpFifo, fifo);
    // GXFifoObj: +0 base, +4 end, +0x0C high watermark, +0x10 low, +0x14 read ptr, +0x18 write ptr, +0x1C count
    const uint32_t fbase = Read32(fifo), end = Read32(fifo + 4), hi = Read32(fifo + 0x0C), lo = Read32(fifo + 0x10);
    const uint32_t rd = Read32(fifo + 0x14), wr = Read32(fifo + 0x18), count = Read32(fifo + 0x1C);
    CP_Write16(0x20, (uint16_t)fbase);
    CP_Write16(0x24, (uint16_t)end);
    CP_Write16(0x30, (uint16_t)count);
    CP_Write16(0x34, (uint16_t)wr);
    CP_Write16(0x38, (uint16_t)rd);
    CP_Write16(0x28, (uint16_t)hi);
    CP_Write16(0x2C, (uint16_t)lo);
    CP_Write16(0x22, (uint16_t)((fbase >> 16) & 0x3FFF));
    CP_Write16(0x26, (uint16_t)((end >> 16) & 0x3FFF));
    CP_Write16(0x32, (uint16_t)((int32_t)count >> 16));
    CP_Write16(0x36, (uint16_t)((wr >> 16) & 0x3FFF));
    CP_Write16(0x3A, (uint16_t)((rd >> 16) & 0x3FFF));
    CP_Write16(0x2A, (uint16_t)(hi >> 16));
    CP_Write16(0x2E, (uint16_t)(lo >> 16));
    const bool linked = Read32(r13 + s_gpf.cpuFifo) == fifo;
    Write8(r13 + s_gpf.linked, linked ? 1 : 0);
    ctrl((en & ~0x0Cu) | (linked ? 0x04u : 0));    // (__GXWriteFifoIntEnable(linked, 0))
    ctrl((en & ~0x10u) | (linked ? 0x10u : 0));    // (__GXFifoLink(linked))
    if (s_gpf.xd)
    {
        CP_Write16(0x02, (uint16_t)(en & ~0x22u));  // (the breakpoint off for a moment, the shadow kept)
        CP_Write16(0x02, (uint16_t)en);
    }
    const uint32_t clr = (Read32(gd + 16) & ~3u) | 3u;   // (__GXWriteFifoIntReset(1, 1): CP 0x04)
    Write32(gd + 16, clr);
    CP_Write16(0x04, (uint16_t)clr);
    ctrl(en | 1u);        // (GP reads on)
}

// ---- GXSetCPUFifo(GXFifoObj* fifo): the FIFO the CPU writes, as the GameCube SDK's GXFifo.c:
// CPUFifo = fifo; if it is the GP's too (linked): the PI's FIFO base, end and write pointer
// (0x0C/0x10/0x14) from the object, CPGPLinked = 1, __GXWriteFifoIntReset(1, 1),
// __GXWriteFifoIntEnable(1, 0), __GXFifoLink(1); if not: unlink if it was linked
// (__GXFifoLink(0), CPGPLinked = 0), watermark interrupts off, then the PI's three registers.
// Pokemon XD calls it with GXSetGPFifo for each display list (some 20,000 control register writes
// in 45 s through the game's code). Checked by hash (the build in 13 games: Batman Begins,
// Call of Duty 1 and 2, Chibi-Robo, NFS Most Wanted, Pokemon XD, Sonic Heroes, Spider-Man 2, Rebel
// Strike, TTYD, Timesplitters, TMNT 2 and 3) and the older one (kSetCPUFifoOld); GPFifo at word 7,
// CPUFifo at 9, CPGPLinked at 31 (28), __GXData from the first helper it calls (word 32, 29).
namespace {
constexpr CodeShape kSetCPUFifo(74,
    "6b 7h 9h 14h 22h 26h 31h 32b 35b 37b 39h 43b 45h 48b 51h 56h 60h 65b 67b 70-72u", 0x9a21e901195a8feb, 0xfa0a6ce703d08f70);
// The older GameCube SDK's (Star Fox Adventures, Pikmin, ...): the write pointer masked with two
// rlwinm (& 0x3FFFFFE0, bit 26 clear: the same register value for a physical address), PPCSync as
// a sync; GPFifo 7, CPUFifo 9, CPGPLinked 28, its first helper call at 29
constexpr CodeShape kSetCPUFifoOld(68,
    "6b 7h 9h 14h 20h 24h 28h 29b 32b 34b 36h 40b 42h 45b 47h 51h 55h 61b 64-66u", 0x34c3e565f13cefc9, 0x5206d1ea9e72f237);
// The Wii SDK's (GXFifo.c, RVL): with interrupts off; a NULL fifo: CPUFifoReady = CPGPLinked = 0
// and its own CPU FIFO object (a copy, at a fixed address) unbound (bind_cpu +0x21, bind_gp
// +0x22 = 0). Else the object copied into its own (+0x00-+0x23: base, end, size, watermarks,
// pointers, count, wrap flag), CPUFifoReady = 1, bind_cpu = 1; then its link check (a static
// function: whether the GP's FIFO is the same buffer, OSReport warnings when the two only
// overlap). Linked: CPGPLinked = 1, bind_gp = 1, the PI's FIFO base, end and write pointer (0x0C,
// 0x10, 0x14) from the copy, __GXWriteFifoIntReset(1, 1) (CP 0x04), __GXWriteFifoIntEnable(1, 0)
// and __GXFifoLink(1) (CP 0x02 twice), all inlined, the CP shadows in __GXData (+0x10, +0x08: r2).
// Not linked: bind_gp = 0; if it was linked, __GXFifoLink(0) and CPGPLinked = 0;
// __GXWriteFifoIntEnable(0, 0); the PI's three registers. Then PPCSync. Its display lists switch
// the CPU FIFO twice each (GXBeginDisplayList, GXEndDisplayList): Super Paper Mario some 40 times
// a second (3 PI and up to 3 CP writes each), Mario Kart Wii, Metroid Prime Trilogy, Skyward
// Sword. One build (Black Knight, Brawl, DKC Returns, Excite Truck, Mario Kart Wii, Metroid Prime
// Trilogy, Super Paper Mario, Sonic Riders: Zero Gravity) and the later
// SDK's (Angry Birds Trilogy, Kirby's Epic Yarn, Skyward Sword, Xenoblade), which copies the
// object with more registers (words 19-39: kSetCPUFifoWiiLater). Checked by hash; its
// variables read from the code: the object's address (lis/addi at words 10/12, again at 19 with
// 22 (21), 45, 91/92, 99), CPUFifoReady (13, 40), CPGPLinked (14, 47, 78, 89), __piReg (48, 54,
// 58, 100, 104, 108), __GXData from r2 (51, 83, 90), __cpReg (64, 70, 75, 87, 97), the link check
// (the bl at 42).
constexpr CodeShape kSetCPUFifoWii(120,
    "4b 6b 10h 12-14h 17b 19h 22h 40h 42b 45h 47-48h 51h 54h 58h 64h 70h 75h 78h 83h 87h 89-92h 97h 99-100h 104h "
    "108h 111b 113b 115b", 0x0dd81df349ad13a0, 0x06fc7bd39e112fe4);
constexpr CodeShape kSetCPUFifoWiiLater(120,
    "4b 6b 10h 12-14h 17b 19h 21h 40h 42b 45h 47-48h 51h 54h 58h 64h 70h 75h 78h 83h 87h 89-92h 97h 99-100h 104h "
    "108h 111b 113b 115b", 0x85479e9a3c1da3a3, 0x9798dfe2391146cb);


struct
{
    bool scanned = false, ok = false, old = false;
    int dataBase = 13;
    int32_t dataPtr = 0, gpFifo = 0, cpuFifo = 0, linked = 0;
    // the Wii SDK's (wii): its CPU FIFO object, CPUFifoReady, __piReg, __cpReg (small data), its link check
    bool wii = false;
    uint32_t obj = 0, linkCheck = 0;
    int32_t cpuReady = 0, piReg = 0, cpReg = 0;
} s_cpf;

// The Wii SDK's GXSetCPUFifo at f (true: s_cpf filled in)
bool ScanSetCPUFifoWii(uint32_t f)
{
    const bool later = CodeIs(f, kSetCPUFifoWiiLater, Code32);
    if (!later && !CodeIs(f, kSetCPUFifoWii, Code32)) return false;
    const auto hiLo = [&](uint32_t hi, uint32_t lo) { return LisAddi(f + 4 * hi, f + 4 * lo); };
    s_cpf.obj = hiLo(10, 12);
    s_cpf.cpuReady = Sda(f + 4 * 13);
    s_cpf.linked = Sda(f + 4 * 14);
    s_cpf.piReg = Sda(f + 4 * 48);
    s_cpf.dataBase = 2;
    s_cpf.dataPtr = Sda(f + 4 * 51);
    s_cpf.cpReg = Sda(f + 4 * 64);
    s_cpf.linkCheck = BranchTarget(f + 4 * 42);
    // (the same variables wherever the code uses them)
    return hiLo(19, later ? 21 : 22) == s_cpf.obj && hiLo(19, 45) == s_cpf.obj && hiLo(91, 92) == s_cpf.obj &&
           hiLo(91, 99) == s_cpf.obj && SameSda(f, { 13, 40 }) && SameSda(f, { 14, 47, 78, 89 }) &&
           SameSda(f, { 48, 54, 58, 100, 104, 108 }) && SameSda(f, { 51, 83, 90 }) && SameSda(f, { 64, 70, 75, 87, 97 });
}

void ScanSetCPUFifo(uint32_t f)
{
    s_cpf.scanned = true;
    s_cpf.old = CodeIs(f, kSetCPUFifoOld, Code32);
    if (!s_cpf.old && !CodeIs(f, kSetCPUFifo, Code32))
    {
        s_cpf.wii = s_cpf.ok = ScanSetCPUFifoWii(f);
        LOG_INFO("native GX: GXSetCPUFifo {}", s_cpf.ok ? "natively (the Wii SDK's)" : "stays the game's (not an SDK build RecompArch knows)");
        return;
    }
    s_cpf.gpFifo = Sda(f + 4 * 7);
    s_cpf.cpuFifo = Sda(f + 4 * 9);
    s_cpf.linked = Sda(f + 4 * (s_cpf.old ? 28 : 31));
    const uint32_t w = Code32(BranchTarget(f + 4 * (s_cpf.old ? 29 : 32)));   // (__GXWriteFifoIntReset's lwz rX,__GXData)
    if (w >> 26 != 32 || (((w >> 16) & 31) != 13 && ((w >> 16) & 31) != 2))
    {
        LOG_INFO("native GX: GXSetCPUFifo stays the game's (__GXData not found)");
        return;
    }
    s_cpf.dataBase = (int)((w >> 16) & 31);
    s_cpf.dataPtr = (int16_t)(w & 0xFFFF);
    s_cpf.ok = true;
    LOG_INFO("native GX: GXSetCPUFifo natively");
}

// The Wii SDK's GXSetCPUFifo(fifo), as its code does it (see kSetCPUFifoWii); false: a fifo
// pointer not reached directly (the caller runs the game's own)
bool SetCPUFifoWii(PPCContext& ctx, uint8_t* base)
{
    const uint32_t r13 = (uint32_t)ctx.r[13], fifo = (uint32_t)ctx.r[3], obj = s_cpf.obj;
    if (fifo && !Direct(fifo)) return false;
    if (!fifo)
    {
        // (no CPU FIFO: not ready, not linked, the copy bound to nothing)
        Write8(r13 + s_cpf.cpuReady, 0);
        Write8(r13 + s_cpf.linked, 0);
        Write8(obj + 0x22, 0);
        Write8(obj + 0x21, 0);
        return true;
    }
    for (uint32_t o = 0; o <= 0x20; o += 4) Write32(obj + o, Read32(fifo + o));   // (the copy, +0x00-+0x23)
    Write8(r13 + s_cpf.cpuReady, 1);
    Write8(obj + 0x21, 1);   // (bind_cpu)
    // its link check (the game's: it reads both objects and may OSReport an overlap); a GXBool in r3
    const uint32_t lr = ctx.lr;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, s_cpf.linkCheck);
    ctx.lr = lr;
    const bool linked = (ctx.r[3] & 0xFF) != 0;
    const uint32_t gd = Read32((uint32_t)ctx.r[2] + s_cpf.dataPtr);
    uint32_t en = Read32(gd + 8);
    auto ctrl = [&](uint32_t v) { en = v; Write32(gd + 8, en); CP_Write16(0x02, (uint16_t)en); };
    auto piRegs = [&] {
        PI_Write32(0x0C, Read32(obj) & 0x3FFFFFFF);              // (base)
        PI_Write32(0x10, Read32(obj + 4) & 0x3FFFFFFF);          // (end)
        PI_Write32(0x14, Read32(obj + 0x18) & 0x1FFFFFE0u);      // (write pointer: rlwimi 0,3,26 into 0, its wrap bit clear)
    };
    if (linked)
    {
        Write8(r13 + s_cpf.linked, 1);
        Write8(obj + 0x22, 1);   // (bind_gp)
        piRegs();
        const uint32_t clr = Read32(gd + 16) | 3u;   // (__GXWriteFifoIntReset(1, 1))
        Write32(gd + 16, clr);
        CP_Write16(0x04, (uint16_t)clr);
        ctrl((en | 0x04u) & ~0x08u);                 // (__GXWriteFifoIntEnable(1, 0))
        ctrl(en | 0x10u);                            // (__GXFifoLink(1))
    }
    else
    {
        Write8(obj + 0x22, 0);
        if (Read8(r13 + s_cpf.linked))
        {
            ctrl(en & ~0x10u);                       // (__GXFifoLink(0))
            Write8(r13 + s_cpf.linked, 0);
        }
        ctrl(en & ~0x0Cu);                           // (__GXWriteFifoIntEnable(0, 0))
        piRegs();
    }
    return true;
}
} // namespace

PPC_OVERRIDE(GXSetCPUFifo)
{
    if (!s_cpf.scanned) ScanSetCPUFifo(GameAddr(GA::GXSetCPUFifo));
    if (s_cpf.ok && s_cpf.wii && SetCPUFifoWii(ctx, base)) return;
    if (!s_cpf.ok || s_cpf.wii || !Direct((uint32_t)ctx.r[3]))
    {
        PPC_ORIGINAL(GXSetCPUFifo);
        return;
    }
    const uint32_t r13 = (uint32_t)ctx.r[13], fifo = (uint32_t)ctx.r[3];
    const uint32_t gd = Read32((uint32_t)ctx.r[s_cpf.dataBase] + s_cpf.dataPtr);
    uint32_t en = Read32(gd + 8);
    auto ctrl = [&](uint32_t v) { en = v; Write32(gd + 8, en); CP_Write16(0x02, (uint16_t)en); };
    auto piRegs = [&] {
        PI_Write32(0x0C, Read32(fifo) & 0x3FFFFFFF);            // (base)
        PI_Write32(0x10, Read32(fifo + 4) & 0x3FFFFFFF);        // (end)
        PI_Write32(0x14, Read32(fifo + 0x18) & (s_cpf.old ? 0x3BFFFFE0u : 0x03FFFFE0u));   // (write pointer, its wrap bit clear)
    };
    Write32(r13 + s_cpf.cpuFifo, fifo);
    if (fifo == Read32(r13 + s_cpf.gpFifo))
    {
        piRegs();
        Write8(r13 + s_cpf.linked, 1);
        const uint32_t clr = (Read32(gd + 16) & ~3u) | 3u;   // (__GXWriteFifoIntReset(1, 1))
        Write32(gd + 16, clr);
        CP_Write16(0x04, (uint16_t)clr);
        ctrl((en & ~0x0Cu) | 0x04u);                          // (__GXWriteFifoIntEnable(1, 0))
        ctrl(en | 0x10u);                                     // (__GXFifoLink(1))
    }
    else
    {
        if (Read8(r13 + s_cpf.linked))
        {
            ctrl(en & ~0x10u);                                // (__GXFifoLink(0))
            Write8(r13 + s_cpf.linked, 0);
        }
        ctrl(en & ~0x0Cu);                                    // (__GXWriteFifoIntEnable(0, 0))
        piRegs();
    }
}

// ---- __GXSaveFifo(void), the Wii SDK's (GXFifo.c): brings the CPU's and the GP's FIFO objects
// up to date from the hardware: the CPU's write pointer and wrap flag from the PI (0x14), the
// GP's read pointer and read/write distance from the CP (0x38/0x3A, 0x30/0x32); then if linked,
// each takes the other's half, else the CPU's distance = write - read (+ size if negative).
// GXGetCPUFifo / GXGetGPFifo call it: Excite Truck every frame (some 8,000 reads of each of the
// four CP registers in 45 s). The same in Black Knight, Brawl, DKC Returns, Excite Truck, Mario
// Kart Wii, Metroid Prime Trilogy and Super Paper Mario but for its small-data flags (CPUFifoReady
// word 4, GPFifoReady 16, CPGPLinked 31) and the two FIFO objects' addresses (lis/addi at words
// 8-9: the CPU's, 20-21: the GP's), masked in the check and read from the code.
namespace {
constexpr CodeShape kSaveFifoWii(64,
    "3b 4h 7-9h 14-15u 16h 19-21h 31h 34-37h 49-50h 59b", 0xfe12f27f0b44a829, 0xf61d011421266f5e);
struct
{
    bool scanned = false, ok = false;
    int32_t cpuReady = 0, gpReady = 0, linked = 0;
    uint32_t cpuObj = 0, gpObj = 0;
} s_save;

void ScanSaveFifo(uint32_t f)
{
    s_save.scanned = true;
    // (the later Wii SDK, Xenoblade, Kirby's Epic Yarn, Angry Birds Trilogy...: words 14-15, the
    // CPU object's wrap flag and write pointer stored, in the other order: either is taken)
    if (!CodeIs(f, kSaveFifoWii, Code32))
    {
        LOG_INFO("native GX: __GXSaveFifo stays the game's (not the Wii SDK's at {:08x})", f);
        return;
    }
    s_save.cpuReady = Sda(f + 4 * 4);
    s_save.gpReady = Sda(f + 4 * 16);
    s_save.linked = Sda(f + 4 * 31);
    s_save.cpuObj = LisAddi(f + 4 * 8, f + 4 * 9);
    s_save.gpObj = LisAddi(f + 4 * 20, f + 4 * 21);
    // (the same objects at the other places: lis r8 / lis r6 / addi r8 / addi r6 at 34-37, the CPU's at 49-50)
    s_save.ok = LisAddi(f + 4 * 34, f + 4 * 36) == s_save.gpObj && LisAddi(f + 4 * 35, f + 4 * 37) == s_save.cpuObj &&
                LisAddi(f + 4 * 49, f + 4 * 50) == s_save.cpuObj;
    LOG_INFO("native GX: __GXSaveFifo {}", s_save.ok ? "natively" : "stays the game's (its objects differ)");
}
} // namespace

PPC_OVERRIDE(__GXSaveFifo)
{
    if (!s_save.scanned) ScanSaveFifo(GameAddr(GA::__GXSaveFifo));
    if (!s_save.ok)
    {
        PPC_ORIGINAL(__GXSaveFifo);
        return;
    }
    const uint32_t r13 = (uint32_t)ctx.r[13], cpu = s_save.cpuObj, gp = s_save.gpObj;
    const bool cpuReady = Read8(r13 + s_save.cpuReady) != 0;
    // GXFifoObj: +0x08 size, +0x14 read pointer, +0x18 write pointer, +0x1C count, +0x20 wrap flag
    if (cpuReady)
    {
        const uint32_t wp = PI_Read32(0x14);
        Write8(cpu + 0x20, (uint8_t)((wp >> 29) & 1));   // (the wrap bit)
        Write32(cpu + 0x18, (wp & 0x1FFFFFE0) + 0x80000000u);
    }
    if (Read8(r13 + s_save.gpReady))
    {
        Write32(gp + 0x14, (((uint32_t)CP_Read16(0x3A) << 16) | CP_Read16(0x38)) + 0x80000000u);
        Write32(gp + 0x1C, ((uint32_t)CP_Read16(0x32) << 16) | CP_Read16(0x30));
    }
    if (Read8(r13 + s_save.linked))
    {
        const uint32_t rd = Read32(gp + 0x14), count = Read32(gp + 0x1C), wr = Read32(cpu + 0x18);
        const uint8_t wrap = Read8(cpu + 0x20);
        Write32(cpu + 0x14, rd);
        Write32(cpu + 0x1C, count);
        Write32(gp + 0x18, wr);
        Write8(gp + 0x20, wrap);
    }
    else if (cpuReady)
    {
        int32_t count = (int32_t)(Read32(cpu + 0x18) - Read32(cpu + 0x14));
        if (count < 0) count += (int32_t)Read32(cpu + 8);
        Write32(cpu + 0x1C, (uint32_t)count);
    }
}

// ---- GXSaveGPFifo(GXFifoObj* fifo), the GameCube SDK's: the GP's read pointer (CP 0x38/0x3A)
// and read/write distance (CP 0x30/0x32) into the object, and if the CPU and GP FIFOs are linked,
// its base, end and write pointer from the PI (0x0C, 0x10, 0x14 with its wrap bit off). Pokemon XD
// calls it three times a frame (some 8,000 reads of each of the four CP registers in 45 s). Named
// by its code (tools/sdk_libs.py EXACT); what's in small data is read from the game's code:
// __cpReg (word 6, again at 12), CPGPLinked (17), __piReg (20, again at 24 and 28)
namespace {
constexpr CodeShape kSaveGPFifo(39, "5b 6h 12h 17h 20h 24h 28h 33b", 0x58f8af49c27691eb, 0xc969654e6b84f407);
struct
{
    bool scanned = false, ok = false;
    int32_t cpReg = 0, linked = 0, piReg = 0;   // their small-data offsets (r13)
} s_saveGp;

void ScanSaveGPFifo(uint32_t f)
{
    s_saveGp.scanned = true;
    if (!CodeIs(f, kSaveGPFifo, Code32))
    {
        LOG_INFO("native GX: GXSaveGPFifo stays the game's (not the GameCube SDK's at {:08x})", f);
        return;
    }
    s_saveGp.cpReg = Sda(f + 4 * 6);
    s_saveGp.linked = Sda(f + 4 * 17);
    s_saveGp.piReg = Sda(f + 4 * 20);
    s_saveGp.ok = Sda(f + 4 * 12) == s_saveGp.cpReg && Sda(f + 4 * 24) == s_saveGp.piReg && Sda(f + 4 * 28) == s_saveGp.piReg;
    LOG_INFO("native GX: GXSaveGPFifo {}", s_saveGp.ok ? "natively" : "stays the game's (its registers differ)");
}
} // namespace

PPC_OVERRIDE(GXSaveGPFifo)
{
    if (!s_saveGp.scanned) ScanSaveGPFifo(GameAddr(GA::GXSaveGPFifo));
    const uint32_t fifo = (uint32_t)ctx.r[3];
    // GXFifoObj: +0x00 base, +0x04 end, +0x14 read pointer, +0x18 write pointer, +0x1C count
    Places place{ ctx };
    const uint32_t start = place(fifo, 4, true), end = place(fifo + 0x04, 4, true), rd = place(fifo + 0x14, 4, true),
                   wr = place(fifo + 0x18, 4, true), dist = place(fifo + 0x1C, 4, true);
    if (!s_saveGp.ok || !place.ok)
    {
        PPC_ORIGINAL(GXSaveGPFifo);
        return;
    }
    Write32(rd, (((uint32_t)CP_Read16(0x3A) << 16) | CP_Read16(0x38)) + 0x80000000u);   // (the CP's read pointer)
    Write32(dist, ((uint32_t)CP_Read16(0x32) << 16) | CP_Read16(0x30));                 // (its read/write distance)
    if (Read8((uint32_t)ctx.r[13] + s_saveGp.linked))
    {
        Write32(start, PI_Read32(0x0C) + 0x80000000u);
        Write32(end, PI_Read32(0x10) + 0x80000000u);
        Write32(wr, (PI_Read32(0x14) & ~0x04000000u) + 0x80000000u);   // (the PI's write pointer, its wrap bit off)
    }
}

// ---- __GXSaveCPUFifoAux(GXFifoObj* fifo), the GameCube SDK's (GXSaveCPUFifo's body after its
// GXFlush): the CPU's FIFO object's base, end and write pointer from the PI (0x0C, 0x10, 0x14 with
// its wrap bit off); when the CPU and GP FIFOs are linked, its read pointer and read/write
// distance from the CP (0x38/0x3A, 0x30/0x32), else the distance from its own pointers (wrapped by
// its size when negative). Pokemon XD calls GXSaveCPUFifo some 3,000 times a second (9,000 PI
// register reads a second). Named by its code (tools/sdk_libs.py EXACT); small data read from the
// game's code: __piReg (word 6, again at 10 and 14), CPGPLinked (19), __cpReg (22, again at 28)
namespace {
constexpr CodeShape kSaveCPUFifo(50, "5b 6h 10h 14h 19h 22h 28h 44b", 0x4af5b3101b9ddb66, 0x3c084262c3dbc738);
// (the same code built with other registers, Thousand-Year Door: the CP's pointers read through
// r5 instead of r4, words 22-32; the same small-data words)
constexpr CodeShape kSaveCPUFifoB(50, "5b 6h 10h 14h 19h 22h 28h 44b", 0x30b151129158a0bd, 0xf58bf22f7711a2a7);
// The first SDK's (Pikmin, Luigi's Mansion, Rogue Leader): the whole of GXSaveCPUFifo in one
// function, its GXFlush (bl at word 8) inside, with interrupts off around it (words 6 and 48);
// the same steps, the FIFO object in r30: __piReg at words 9, 13, 17, CPGPLinked 22, __cpReg 25
// and 31
constexpr CodeShape kSaveCPUFifoFirst(55,
    "6b 8b 9h 13h 17h 22h 25h 31h 48b 52-53u", 0x9678835f04ebb5f6, 0x32c0e7e5fa38ad3b);
struct
{
    bool scanned = false, ok = false;
    int32_t piReg = 0, linked = 0, cpReg = 0;   // their small-data offsets (r13)
    uint32_t flush = 0;   // the first SDK's: its GXFlush, called first
} s_saveCpu;

void ScanSaveCPUFifo(uint32_t f)
{
    s_saveCpu.scanned = true;
    // (the first SDK's later builds, Star Fox Adventures, Animal Crossing, 4x4 Evolution 2, Enter
    // the Matrix, Spider-Man 2, Rebel Strike, The Clone Wars, the Zelda multi pack: the same code
    // with its epilogue's mtlr and addi r1 (words 52 and 53) the other way round: either is taken)
    if (CodeIs(f, kSaveCPUFifoFirst, Code32))
    {
        const uint32_t bl = Code32(f + 4 * 8);
        s_saveCpu.flush = f + 4 * 8 + (uint32_t)(((int32_t)(bl << 6)) >> 6 & ~3);
        s_saveCpu.piReg = Sda(f + 4 * 9);
        s_saveCpu.linked = Sda(f + 4 * 22);
        s_saveCpu.cpReg = Sda(f + 4 * 25);
        s_saveCpu.ok = Sda(f + 4 * 13) == s_saveCpu.piReg && Sda(f + 4 * 17) == s_saveCpu.piReg &&
                       Sda(f + 4 * 31) == s_saveCpu.cpReg;
        LOG_INFO("native GX: __GXSaveCPUFifoAux (the first SDK's) {}", s_saveCpu.ok ? "natively" : "stays the game's");
        return;
    }
    if (!CodeIs(f, kSaveCPUFifo, Code32) && !CodeIs(f, kSaveCPUFifoB, Code32))
    {
        LOG_INFO("native GX: __GXSaveCPUFifoAux stays the game's (not the GameCube SDK's at {:08x})", f);
        return;
    }
    s_saveCpu.piReg = Sda(f + 4 * 6);
    s_saveCpu.linked = Sda(f + 4 * 19);
    s_saveCpu.cpReg = Sda(f + 4 * 22);
    s_saveCpu.ok = Sda(f + 4 * 10) == s_saveCpu.piReg && Sda(f + 4 * 14) == s_saveCpu.piReg && Sda(f + 4 * 28) == s_saveCpu.cpReg;
    LOG_INFO("native GX: __GXSaveCPUFifoAux {}", s_saveCpu.ok ? "natively" : "stays the game's (its registers differ)");
}
} // namespace

PPC_OVERRIDE(__GXSaveCPUFifoAux)
{
    if (!s_saveCpu.scanned) ScanSaveCPUFifo(GameAddr(GA::__GXSaveCPUFifoAux));
    const uint32_t fifo = (uint32_t)ctx.r[3];
    // GXFifoObj: +0x00 base, +0x04 end, +0x08 size, +0x14 read pointer, +0x18 write pointer, +0x1C count
    uint32_t start = 0, end = 0, size = 0, rd = 0, wr = 0, dist = 0;
    const auto lookUp = [&] {
        Places place{ ctx };
        start = place(fifo, 4, true), end = place(fifo + 0x04, 4, true), size = place(fifo + 0x08, 4, false);
        rd = place(fifo + 0x14, 4, true), wr = place(fifo + 0x18, 4, true), dist = place(fifo + 0x1C, 4, true);
        return place.ok;
    };
    if (!s_saveCpu.ok || !lookUp())
    {
        PPC_ORIGINAL(__GXSaveCPUFifoAux);
        return;
    }
    if (s_saveCpu.flush)   // (the first SDK's: its GXFlush first, as its own code does)
    {
        const uint32_t lr = ctx.lr;
        ctx.lr = 0;
        ppc_call_indirect(ctx, base, s_saveCpu.flush);
        ctx.lr = lr;
        // (the flush is game code: a page fault in it can have put the object's page out. The game's
        // own function then does all of it; a second GXFlush only pads the pipe with 32 zero bytes)
        if (!Direct(fifo) && !lookUp())
        {
            ctx.r[3] = fifo;
            PPC_ORIGINAL(__GXSaveCPUFifoAux);
            return;
        }
    }
    Write32(start, PI_Read32(0x0C) + 0x80000000u);
    Write32(end, PI_Read32(0x10) + 0x80000000u);
    Write32(wr, (PI_Read32(0x14) & ~0x04000000u) + 0x80000000u);   // (the PI's write pointer, its wrap bit off)
    if (Read8((uint32_t)ctx.r[13] + s_saveCpu.linked))
    {
        Write32(rd, (((uint32_t)CP_Read16(0x3A) << 16) | CP_Read16(0x38)) + 0x80000000u);   // (the CP's read pointer)
        Write32(dist, ((uint32_t)CP_Read16(0x32) << 16) | CP_Read16(0x30));                 // (its read/write distance)
    }
    else
    {
        int32_t count = (int32_t)(Read32(wr) - Read32(rd));
        if (count < 0) count += (int32_t)Read32(size);
        Write32(dist, (uint32_t)count);
    }
}

// ---- GXEndDisplayList(void), the GameCube SDK's (GXDisplayList.c): the end of a display list
// the game recorded into its own buffer. Its state brought up to date first (__GXSetDirtyState
// when __GXData's dirty flags say so; Thousand-Year Door's build calls GXFlush instead, which does
// that and pads the pipe); the PI's CPU FIFO write pointer read for its wrap bit (0xCC003014, bit
// 26: the list overflowed its buffer); __GXSaveCPUFifoAux(&DisplayListFifo) (the list's FIFO
// object from the PI); GXSetCPUFifo(OldCPUFifo) (back to the FIFO it was writing before
// GXBeginDisplayList); __GXData put back from the copy GXBeginDisplayList made (__savedGXdata,
// right after DisplayListFifo), its word +8 (the CP control shadow) kept, when the library saves
// its context around lists (__GXData's dlSaveContext); not in a list any more (inDispList = 0);
// returns the list's size (DisplayListFifo.count), or 0 when it overflowed. Thousand-Year Door
// calls it some 60 times a second and Pikmin some 40 (each a PI read through the game's code:
// all of their PI accesses). Natively the same steps, with the game's own functions called where
// it calls them (the FIFO ones are native too) and the wrap bit read from the runtime (PI_Read32,
// as the other FIFO natives; gx_fifo.cpp's PI never sets it, as Dolphin's doesn't). The interrupt
// switch around the copy (OSDisableInterrupts / OSRestoreInterrupts) has nothing to do here:
// native code isn't interrupted.
// Three builds, checked by hash with their variables read from the code (small-data and
// __GXData field offsets differ by SDK version, so they are masked):
//   the first SDK's (Luigi's Mansion, Pikmin, Rogue Leader): a 32-byte frame, the dirty check;
//   a later GameCube SDK's (Star Fox Adventures, ...): the same with a 24-byte frame;
//   Thousand-Year Door's: the 24-byte frame, GXFlush called first, __GXData from r2.
// The Wii SDK's (Brawl, Mario Kart Wii, ...) reads no register itself (its helpers do) and stays
// the game's.
namespace {
// (from "lwz r4,__piReg(r13)" on, the same in all three: __GXData's loads masked to their base
// register and offset, its fields' offsets masked)
// (the function in pieces, by its frame's size, 32 or 24 bytes: the prologue, the dirty check, and
// from its end to the function's)
constexpr CodeShape kEndDLHead32(9, "1d 5s", 0xb03c3accc4f95d7a, 0x7529588f46d8bb45);
constexpr CodeShape kEndDLHead24(9, "1d 5s", 0x6214ef5239a6d3c8, 0x0468543e04087bfb);
constexpr CodeShape kEndDLDirty(5, "0s 1h 4b", 0x58f3f54ff46ba235, 0x74a32d3c4fad6fee);
constexpr CodeShape kEndDLTail32(39,
    "0h 4b 5h 6b 7s 8h 11b 12s 14h 18b 19s 22b 23s 26h", 0x3e48c63e6c82d3fb, 0x1da49e26fc9241b9);
constexpr CodeShape kEndDLTail24(39,
    "0h 4b 5h 6b 7s 8h 11b 12s 14h 18b 19s 22b 23s 26h", 0x2743d1c051bcc499, 0x84e06475b2e51e8c);
struct
{
    bool scanned = false, ok = false;
    uint32_t fifo = 0;              // DisplayListFifo (__savedGXdata right after it, +0x24)
    int gxBase = 13;                // __GXData's pointer: r13 or r2 ...
    int32_t gxPtr = 0;              // ... and its offset
    int32_t piReg = 0, oldCpu = 0;  // small data: __piReg, OldCPUFifo
    int32_t dirty = 0, saveCtx = 0, inList = 0, size = 0;   // __GXData's fields (dirtyState, dlSaveContext, inDispList), its size
    uint32_t setDirty = 0, flush = 0;   // the first call: __GXSetDirtyState (when dirty) or GXFlush (always)
    uint32_t saveAux = 0, setCpu = 0;   // __GXSaveCPUFifoAux, GXSetCPUFifo
    bool mmuSaidOk = false, mmuSaidNo = false;   // (a paging game's outcome logged: EndDlDirect)
} s_endDl;

void ScanEndDisplayList(uint32_t f)
{
    s_endDl.scanned = true;
    const auto fail = [&](const char* why) { LOG_INFO("native GX: GXEndDisplayList stays the game's ({} at {:08x})", why, f); };
    // the prologue: DisplayListFifo's address built through r3 or r4 (words 1 and 5)
    const uint32_t rd = (Code32(f + 4) >> 21) & 31;
    const bool f32 = CodeIs(f, kEndDLHead32, Code32);
    if ((!f32 && !CodeIs(f, kEndDLHead24, Code32)) || (rd != 3 && rd != 4) || ((Code32(f + 20) >> 16) & 31) != rd)
        return fail("not the SDK's prologue");
    s_endDl.fifo = LisAddi(f + 4, f + 20);
    // the first call: GXFlush (one bl) or the dirty check (kEndDLDirty)
    uint32_t t = f + 36;
    if ((Code32(t) & kBlMask) == 0x48000001)
    {
        s_endDl.flush = BranchTarget(t);
        t += 4;
    }
    else
    {
        if (!CodeIs(t, kEndDLDirty, Code32)) return fail("not the SDK's dirty check");
        s_endDl.dirty = (int16_t)(Code32(t + 4) & 0xFFFF);
        s_endDl.setDirty = BranchTarget(t + 16);
        t += 20;
    }
    if (!CodeIs(t, f32 ? kEndDLTail32 : kEndDLTail24, Code32)) return fail("not the SDK's code");
    // __GXData's loads (tail words 7, 12, 19, 23, and the dirty check's): one base register and offset
    const uint32_t gx = Code32(t + 4 * 7) & 0x001FFFFF;
    const int base = (int)(gx >> 16);
    bool gxSame = base == 13 || base == 2;
    for (uint32_t i : { 12u, 19u, 23u }) gxSame = gxSame && (Code32(t + 4 * i) & 0x001FFFFF) == gx;
    if (s_endDl.setDirty) gxSame = gxSame && (Code32(f + 36) & 0x001FFFFF) == gx;
    if (!gxSame) return fail("__GXData not found");
    s_endDl.gxBase = base;
    s_endDl.gxPtr = (int16_t)(gx & 0xFFFF);
    s_endDl.piReg = Sda(t);
    s_endDl.saveAux = BranchTarget(t + 4 * 4);
    s_endDl.oldCpu = Sda(t + 4 * 5);
    s_endDl.setCpu = BranchTarget(t + 4 * 6);
    s_endDl.saveCtx = (int16_t)(Code32(t + 4 * 8) & 0xFFFF);
    s_endDl.size = (int16_t)(Code32(t + 4 * 14) & 0xFFFF);
    s_endDl.inList = (int16_t)(Code32(t + 4 * 26) & 0xFFFF);
    s_endDl.ok = s_endDl.size > 0;
    LOG_INFO("native GX: GXEndDisplayList {}{}", s_endDl.ok ? "natively" : "stays the game's (its __GXData size)",
             s_endDl.flush ? " (GXFlush first)" : "");
}

// A game function called from a native with one argument (r3), at the caller's stack pointer;
// its result (r3)
uint32_t CallGx(PPCContext& ctx, uint8_t* base, uint32_t fn, uint32_t a = 0)
{
    const uint32_t lr = ctx.lr;
    ctx.r[3] = a;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, fn);
    ctx.lr = lr;
    return (uint32_t)ctx.r[3];
}

// Whether every byte of [a, a+n) is reached without the MMU (Direct), checked page by page (4 KB,
// the smallest unit a translation covers); false for a range that wraps the address space
bool DirectRange(uint32_t a, uint32_t n)
{
    if (n == 0) return true;
    const uint32_t last = a + (n - 1);
    if (last < a) return false;
    for (uint32_t p = a & ~0xFFFu;; p += 0x1000)
    {
        if (!Direct(std::max(p, a))) return false;
        if (p == (last & ~0xFFFu)) return true;
    }
}

// A paging game (Clone Wars, Rogue Leader, Rebel Strike, TimeSplitters: Future Perfect; g_mmuGame):
// whether every address GXEndDisplayList's native touches itself is one the game's generated
// code reaches without translating it (Direct: ppc_mmu_ea passes the BAT areas straight
// through), so no access of the native's can page-fault and no page fault in the game's functions
// it calls in between (their DSIs run the game's pager, which can map a page out) can move what it
// reads or writes. Translated addresses (the page table, or a BAT outside those areas) are not
// taken here: the native checks before its first call and can't go back to the game's code after
// it, so a page that went out meanwhile would have to fault in the native. Those run the game's
// own function, whose own accesses fault where its code makes them. Checked: the small-data words
// (__piReg, OldCPUFifo, the __GXData pointer: r13/r2 never change), __GXData's fields and the
// copy's destination (a const pointer in the SDK: GXInit's gxData, the same after the calls),
// DisplayListFifo's count and the copy's source (__savedGXdata), each range page by page.
bool EndDlDirect(PPCContext& ctx)
{
    const uint32_t r13 = (uint32_t)ctx.r[13];
    const uint32_t gdAt = (uint32_t)ctx.r[s_endDl.gxBase] + s_endDl.gxPtr;
    if (!DirectRange(r13 + s_endDl.piReg, 4) || !DirectRange(r13 + s_endDl.oldCpu, 4) || !DirectRange(gdAt, 4))
        return false;
    const uint32_t gd = Read32(gdAt);   // (reached directly: checked just above)
    const uint32_t fifo = s_endDl.fifo, size = (uint32_t)s_endDl.size;
    // __GXData: the copy's destination (which holds the +8 word), its flags (the dirty word, read
    // only by the builds with the dirty check), and DisplayListFifo's count and __savedGXdata
    const bool ok = DirectRange(gd, size) && DirectRange(gd + 8, 4) && DirectRange(gd + s_endDl.saveCtx, 1) &&
                    DirectRange(gd + s_endDl.inList, 1) && (!s_endDl.setDirty || DirectRange(gd + s_endDl.dirty, 4)) &&
                    DirectRange(fifo + 0x1C, 4) && DirectRange(fifo + 0x24, size);
    // (said once each way per program, for the log: which one a paging game got)
    bool& said = ok ? s_endDl.mmuSaidOk : s_endDl.mmuSaidNo;
    if (!said)
    {
        said = true;
        LOG_INFO("native GX: GXEndDisplayList in a paging game: {} (__GXData {:08x}, DisplayListFifo {:08x})",
                 ok ? "natively, everything it touches reached directly" : "the game's own this time (an address it touches is translated)",
                 gd, fifo);
    }
    return ok;
}
} // namespace

// u32 GXEndDisplayList(void)
PPC_OVERRIDE(GXEndDisplayList)
{
    if (!s_endDl.scanned) ScanEndDisplayList(GameAddr(GA::GXEndDisplayList));
    const uint32_t r13 = (uint32_t)ctx.r[13];
    // (only while __piReg holds the PI's base, as GXInit sets it, and __GXData is reached directly;
    // in a paging game only when everything it touches is reached directly too: EndDlDirect, checked
    // first so the two reads after it are of addresses known to be direct. A game that doesn't
    // page skips it: the same checks as before for those)
    const uint32_t gdAt = (uint32_t)ctx.r[s_endDl.gxBase] + s_endDl.gxPtr;
    if (!s_endDl.ok || (g_mmuGame && !EndDlDirect(ctx)) || Read32(r13 + s_endDl.piReg) != 0xCC003000 ||
        !Direct(Read32(gdAt)))
    {
        PPC_ORIGINAL(GXEndDisplayList);
        return;
    }
    const uint32_t fifo = s_endDl.fifo;
    if (s_endDl.flush)
        CallGx(ctx, base, s_endDl.flush);   // (GXFlush: the dirty state and the pipe)
    else if (Read32(Read32(gdAt) + s_endDl.dirty))
        CallGx(ctx, base, s_endDl.setDirty);   // (__GXSetDirtyState)
    const bool overflowed = (PI_Read32(0x14) >> 26) & 1;   // (rlwinm r30,r0,6,31,31: the wrap bit)
    CallGx(ctx, base, s_endDl.saveAux, fifo);                       // __GXSaveCPUFifoAux(&DisplayListFifo)
    CallGx(ctx, base, s_endDl.setCpu, Read32(r13 + s_endDl.oldCpu));   // GXSetCPUFifo(OldCPUFifo)
    const uint32_t gd = Read32(gdAt);
    if (Read8(gd + s_endDl.saveCtx))
    {
        // memcpy(__GXData, &__savedGXdata, sizeof(GXData)) with its +8 word kept
        const uint32_t keep = Read32(gd + 8);
        std::memmove(g_base + gd, g_base + fifo + 0x24, (size_t)s_endDl.size);
        Write32(gd + 8, keep);
    }
    Write8(gd + s_endDl.inList, 0);
    ctx.r[3] = overflowed ? 0 : Read32(fifo + 0x1C);   // (DisplayListFifo.count)
}

// ---- GXRedirectWriteGatherPipe(void* ptr) / GXRestoreWriteGatherPipe(void), the GameCube SDK's
// (GXFifo.c): the CPU's writes to the command port sent to a buffer in RAM instead of the FIFO,
// and back. Redirect: GXFlush; WPAR set to the command port (which resets the gather pipe:
// cpu.cpp mtspr 921, gx_fifo.cpp GX_ResetGatherPipe); if the CPU and GP FIFOs are linked,
// unlinked (CP control bit 4 off, then the watermark interrupts, bits 2 and 3); the CPU FIFO
// object's write pointer from the PI (0x14, its wrap bit off); then the PI's FIFO base 0, end
// 0x04000000 and write pointer = the buffer (0x0C, 0x10, 0x14); returns 0xCC008000. Restore: 31
// zero bytes into the pipe (they finish the buffer's last burst; what is left over is dropped by
// the WPAR write right after, as on the hardware: gx_fifo.cpp GX_ResetGatherPipe says why that
// matters to Batman Begins); WPAR again; the PI's three FIFO registers back from the CPU FIFO
// object; if linked, __GXWriteFifoIntReset(1, 1), __GXWriteFifoIntEnable(1, 0), __GXFifoLink(1).
// Batman Begins skins its characters through them every frame (some 190 command processor and
// 240 PI register writes a second through its code). One build, checked by hash (Batman
// Begins, Call of Duty 2; tools/sdk_libs.py EXACT names them). Their small-data words are read
// from the code: Redirect's CPGPLinked (word 17), __GXData (20), __cpReg (26, again at 35),
// __piReg (37, again at 47, 50, 52), CPUFifo (39), its GXFlush (the bl at word 10); Restore's
// CPUFifo (48, again at 54, 59), __piReg (50, again at 55, 60), CPGPLinked (66), __GXData (69),
// __cpReg (78, again at 87, 93). The helpers they call (OSDisableInterrupts, PPCMfwpar's wait
// for the pipe to empty, PPCSync) have nothing to do here: native code isn't interrupted, and our
// pipe never reports bytes still on their way (WPAR bit 0).
namespace {
constexpr CodeShape kRedirectGP(66,
    "8b 10-11b 16b 17h 20h 26h 35h 37h 39h 47h 50h 52h 54b 56b", 0xd9dd0d33be9a23d4, 0x052fe22837b35218);
constexpr CodeShape kRestoreGP(104,
    "6b 41-42b 47b 48h 50h 54-55h 59-60h 66h 69h 78h 87h 93h 95b 97b", 0x8f54d29515e72d88, 0xa40e0d8522380366);

// What the two keep in small data (offsets from r13), read from their code
struct GatherPipeVars
{
    bool scanned = false, ok = false;
    int32_t linked = 0, gxData = 0, cpReg = 0, piReg = 0, cpuFifo = 0;
    uint32_t flush = 0;   // Redirect's GXFlush
};
GatherPipeVars s_redirect, s_restore;

void ScanRedirectGP(uint32_t f)
{
    s_redirect.scanned = true;
    s_redirect.ok = CodeIs(f, kRedirectGP, Code32) && SameSda(f, { 26, 35 }) && SameSda(f, { 37, 47, 50, 52 });
    if (s_redirect.ok)
    {
        s_redirect.linked = Sda(f + 4 * 17);
        s_redirect.gxData = Sda(f + 4 * 20);
        s_redirect.cpReg = Sda(f + 4 * 26);
        s_redirect.piReg = Sda(f + 4 * 37);
        s_redirect.cpuFifo = Sda(f + 4 * 39);
        s_redirect.flush = BranchTarget(f + 4 * 10);
    }
    LOG_INFO("native GX: GXRedirectWriteGatherPipe {}", s_redirect.ok ? "natively" : "stays the game's (not the GameCube SDK's)");
}

void ScanRestoreGP(uint32_t f)
{
    s_restore.scanned = true;
    s_restore.ok = CodeIs(f, kRestoreGP, Code32) && SameSda(f, { 48, 54, 59 }) && SameSda(f, { 50, 55, 60 }) &&
                   SameSda(f, { 78, 87, 93 });
    if (s_restore.ok)
    {
        s_restore.cpuFifo = Sda(f + 4 * 48);
        s_restore.piReg = Sda(f + 4 * 50);
        s_restore.linked = Sda(f + 4 * 66);
        s_restore.gxData = Sda(f + 4 * 69);
        s_restore.cpReg = Sda(f + 4 * 78);
    }
    LOG_INFO("native GX: GXRestoreWriteGatherPipe {}", s_restore.ok ? "natively" : "stays the game's (not the GameCube SDK's)");
}

// Whether the register bases are as GXInit set them (__cpReg 0xCC000000, __piReg 0xCC003000) and
// the CPU FIFO object is reached without the MMU: else the game's own code runs
bool GatherPipeVarsHold(PPCContext& ctx, const GatherPipeVars& v)
{
    const uint32_t r13 = (uint32_t)ctx.r[13];
    return Read32(r13 + v.cpReg) == 0xCC000000 && Read32(r13 + v.piReg) == 0xCC003000 && Direct(Read32(r13 + v.cpuFifo));
}
} // namespace

PPC_OVERRIDE(GXRedirectWriteGatherPipe)
{
    if (!s_redirect.scanned) ScanRedirectGP(GameAddr(GA::GXRedirectWriteGatherPipe));
    if (!s_redirect.ok || !GatherPipeVarsHold(ctx, s_redirect))
    {
        PPC_ORIGINAL(GXRedirectWriteGatherPipe);
        return;
    }
    const uint32_t ptr = (uint32_t)ctx.r[3];
    // GXFlush (the game's: the dirty state sent, the pipe padded to a whole burst)
    const uint32_t lr = ctx.lr;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, s_redirect.flush);
    ctx.lr = lr;
    ppc_mtspr(ctx, base, 921, 0x0C008000);   // (PPCMtwpar: the gather pipe reset)
    const uint32_t r13 = (uint32_t)ctx.r[13];
    if (Read8(r13 + s_redirect.linked))
    {
        // (__GXFifoLink(0), then __GXWriteFifoIntEnable(0, 0), with __GXData->cpEnable kept)
        const uint32_t gd = Read32(r13 + s_redirect.gxData);
        uint32_t en = Read32(gd + 8) & ~0x10u;
        Write32(gd + 8, en);
        CP_Write16(0x02, (uint16_t)en);
        en &= ~0x0Cu;
        Write32(gd + 8, en);
        CP_Write16(0x02, (uint16_t)en);
    }
    // CPUFifo->wrPtr (+0x18) from the PI's write pointer, its wrap bit off
    Write32(Read32(r13 + s_redirect.cpuFifo) + 0x18, (PI_Read32(0x14) & ~0x04000000u) + 0x80000000u);
    PI_Write32(0x0C, 0);                        // (base)
    PI_Write32(0x10, 0x04000000);               // (end: all of memory)
    PI_Write32(0x14, ptr & 0x03FFFFE0u);        // (write pointer: the buffer, its wrap bit clear)
    ctx.r[3] = 0xCC008000;                      // (the command port, where the game now writes)
}

PPC_OVERRIDE(GXRestoreWriteGatherPipe)
{
    if (!s_restore.scanned) ScanRestoreGP(GameAddr(GA::GXRestoreWriteGatherPipe));
    if (!s_restore.ok || !GatherPipeVarsHold(ctx, s_restore))
    {
        PPC_ORIGINAL(GXRestoreWriteGatherPipe);
        return;
    }
    // 31 zero bytes into the pipe, after what the game has staged (GX_PipeTake), as its stb's would
    static const uint8_t kZeros[31] = {};
    GX_PipeTake();
    GPFifo_WriteBytes(kZeros, sizeof kZeros);
    ppc_mtspr(ctx, base, 921, 0x0C008000);   // (PPCMtwpar: what is left of them dropped)
    // the PI's FIFO registers from the CPU's FIFO object: +0 base, +4 end, +0x18 write pointer
    const uint32_t r13 = (uint32_t)ctx.r[13], fifo = Read32(r13 + s_restore.cpuFifo);
    PI_Write32(0x0C, Read32(fifo) & 0x3FFFFFFF);
    PI_Write32(0x10, Read32(fifo + 4) & 0x3FFFFFFF);
    PI_Write32(0x14, Read32(fifo + 0x18) & 0x03FFFFE0u);   // (its wrap bit clear)
    if (Read8(r13 + s_restore.linked))
    {
        const uint32_t gd = Read32(r13 + s_restore.gxData);
        const uint32_t clr = Read32(gd + 16) | 3u;   // (__GXWriteFifoIntReset(1, 1): CP 0x04)
        Write32(gd + 16, clr);
        CP_Write16(0x04, (uint16_t)clr);
        uint32_t en = (Read32(gd + 8) & ~0x0Cu) | 0x04u;   // (__GXWriteFifoIntEnable(1, 0))
        Write32(gd + 8, en);
        CP_Write16(0x02, (uint16_t)en);
        en |= 0x10u;                                        // (__GXFifoLink(1))
        Write32(gd + 8, en);
        CP_Write16(0x02, (uint16_t)en);
    }
}

// ---- The GX library's pixel engine pokes (GXPixel.c: GXPokeAlphaMode, GXPokeAlphaRead,
// GXPokeAlphaUpdate, GXPokeBlendMode, GXPokeColorUpdate, GXPokeDstAlpha, GXPokeDither,
// GXPokeZMode): the PE's EFB access registers (0x00 Z mode, 0x02 alpha/blend config, 0x04
// destination alpha, 0x06 alpha mode, 0x08 alpha read), which say how the CPU's EFB pokes are
// tested and blended. The Zelda Ocarina multi pack's emulator (zlj_f) sets all of them every
// frame (some 320 PE register accesses a second through its code). The first GameCube SDK's
// build (shape 0 of tools/fn_shapes.py: 14 games, the Zelda pack's three programs among them),
// checked by hash with __peReg's small-data offset masked; done natively only while that
// word holds the PE's register base (0xCC001000), as GXInit sets it. Each computes the
// register's value as the game's instructions do (the rlwinm masks below, with what bits the
// game's code would let through: the arguments aren't masked to their fields), from the
// register itself for the read-modify-write ones (0x02).
namespace {
constexpr CodeShape kPokeAlphaMode(5, "0h", 0x542acfc19e6b3fee, 0x9008377cc94726d5);
constexpr CodeShape kPokeAlphaRead(5, "1h", 0xaf6c56ca90e20bdc, 0xfcb22c4d6b3da8c3);
constexpr CodeShape kPokeAlphaUpdate(7, "0h", 0xdf255072ea4e6d79, 0xb721b85711ea8383);
constexpr CodeShape kPokeBlendMode(34, "0h", 0x54fdb345d99b6b73, 0x524af4a3491feef7);
constexpr CodeShape kPokeColorUpdate(7, "0h", 0x3aa73e9cb50774fb, 0xe82cc683c5998fbb);
constexpr CodeShape kPokeDstAlpha(5, "0h", 0x0fbf6b0ffd259c35, 0xf821e0b7b08c8169);
constexpr CodeShape kPokeDither(7, "0h", 0x79cd279eea8f8256, 0x8aa95e8d7d78e41c);
constexpr CodeShape kPokeZMode(10, "1h", 0xd6157087b9906107, 0xb84e24b4565d5f83);

// One poke function: whether it is the SDK's code (-1 not checked yet) and __peReg's offset
struct PokeFn
{
    int state = -1;
    int32_t peReg = 0;
};
PokeFn s_pokeAlphaMode, s_pokeAlphaRead, s_pokeAlphaUpdate, s_pokeBlendMode, s_pokeColorUpdate, s_pokeDstAlpha,
    s_pokeDither, s_pokeZMode;

// Whether the poke can be done natively: the game's function is the table's (checked once; regWord:
// the word that loads __peReg) and __peReg holds the PE's base now
bool PokeNative(PPCContext& ctx, PokeFn& p, uint32_t f, const CodeShape& code, uint32_t regWord, const char* name)
{
    if (p.state < 0)
    {
        p.state = CodeIs(f, code, Code32) ? 1 : 0;
        p.peReg = Sda(f + 4 * regWord);
        LOG_INFO("native GX: {} {}", name, p.state ? "natively" : "stays the game's (not the first GameCube SDK's)");
    }
    return p.state && Read32((uint32_t)ctx.r[13] + p.peReg) == 0xCC001000;
}
uint32_t Arg(PPCContext& ctx, int i) { return (uint32_t)ctx.r[3 + i]; }
} // namespace

// void GXPokeAlphaMode(GXCompare func, u8 threshold): PE 0x06 = func << 8 | threshold
PPC_OVERRIDE(GXPokeAlphaMode)
{
    if (!PokeNative(ctx, s_pokeAlphaMode, GameAddr(GA::GXPokeAlphaMode), kPokeAlphaMode, 0, "GXPokeAlphaMode"))
    {
        PPC_ORIGINAL(GXPokeAlphaMode);
        return;
    }
    PE_Write16(0x06, (uint16_t)(((Arg(ctx, 0) << 8) & 0xFFFFFF00u) | (Arg(ctx, 1) & 0xFF)));
}

// void GXPokeAlphaRead(GXAlphaReadMode mode): PE 0x08 = mode, bit 2 set
PPC_OVERRIDE(GXPokeAlphaRead)
{
    if (!PokeNative(ctx, s_pokeAlphaRead, GameAddr(GA::GXPokeAlphaRead), kPokeAlphaRead, 1, "GXPokeAlphaRead"))
    {
        PPC_ORIGINAL(GXPokeAlphaRead);
        return;
    }
    PE_Write16(0x08, (uint16_t)((Arg(ctx, 0) & ~4u) | 4u));
}

// void GXPokeAlphaUpdate(GXBool update): PE 0x02 bit 4
PPC_OVERRIDE(GXPokeAlphaUpdate)
{
    if (!PokeNative(ctx, s_pokeAlphaUpdate, GameAddr(GA::GXPokeAlphaUpdate), kPokeAlphaUpdate, 0, "GXPokeAlphaUpdate"))
    {
        PPC_ORIGINAL(GXPokeAlphaUpdate);
        return;
    }
    PE_Write16(0x02, (uint16_t)((PE_Read16(0x02) & ~0x10u) | ((Arg(ctx, 0) << 4) & 0xFF0u)));
}

// void GXPokeColorUpdate(GXBool update): PE 0x02 bit 3
PPC_OVERRIDE(GXPokeColorUpdate)
{
    if (!PokeNative(ctx, s_pokeColorUpdate, GameAddr(GA::GXPokeColorUpdate), kPokeColorUpdate, 0, "GXPokeColorUpdate"))
    {
        PPC_ORIGINAL(GXPokeColorUpdate);
        return;
    }
    PE_Write16(0x02, (uint16_t)((PE_Read16(0x02) & ~0x08u) | ((Arg(ctx, 0) << 3) & 0x7F8u)));
}

// void GXPokeDither(GXBool dither): PE 0x02 bit 2
PPC_OVERRIDE(GXPokeDither)
{
    if (!PokeNative(ctx, s_pokeDither, GameAddr(GA::GXPokeDither), kPokeDither, 0, "GXPokeDither"))
    {
        PPC_ORIGINAL(GXPokeDither);
        return;
    }
    PE_Write16(0x02, (uint16_t)((PE_Read16(0x02) & ~0x04u) | ((Arg(ctx, 0) << 2) & 0x3FCu)));
}

// void GXPokeBlendMode(GXBlendMode type, GXBlendFactor src, GXBlendFactor dst, GXLogicOp op): PE 0x02's
// blend enable (bit 0: blend or subtract), logic op enable (bit 1), subtract (bit 11), op (12-15),
// source factor (8-10), destination factor (5-7), in the game's order
PPC_OVERRIDE(GXPokeBlendMode)
{
    if (!PokeNative(ctx, s_pokeBlendMode, GameAddr(GA::GXPokeBlendMode), kPokeBlendMode, 0, "GXPokeBlendMode"))
    {
        PPC_ORIGINAL(GXPokeBlendMode);
        return;
    }
    const uint32_t type = Arg(ctx, 0), src = Arg(ctx, 1), dst = Arg(ctx, 2), op = Arg(ctx, 3);
    uint32_t v = PE_Read16(0x02);
    v = (v & ~1u) | (type == 1 || type == 3 ? 1u : 0u);
    v = (v & ~0x800u) | (type == 3 ? 0x800u : 0u);
    v = (v & ~0x002u) | (type == 2 ? 0x002u : 0u);
    v = (v & ~0xF000u) | (op << 12);
    v = (v & ~0x700u) | (src << 8);
    v = (v & ~0x0E0u) | (dst << 5);
    PE_Write16(0x02, (uint16_t)v);   // (the game's code also sets the BP register ID 0x41 above: not in the halfword)
}

// void GXPokeDstAlpha(GXBool enable, u8 alpha): PE 0x04 = enable << 8 | alpha
PPC_OVERRIDE(GXPokeDstAlpha)
{
    if (!PokeNative(ctx, s_pokeDstAlpha, GameAddr(GA::GXPokeDstAlpha), kPokeDstAlpha, 0, "GXPokeDstAlpha"))
    {
        PPC_ORIGINAL(GXPokeDstAlpha);
        return;
    }
    PE_Write16(0x04, (uint16_t)(((Arg(ctx, 0) << 8) & 0xFF00u) | (Arg(ctx, 1) & 0xFF)));
}

// void GXPokeZMode(GXBool compare, GXCompare func, GXBool update): PE 0x00 = compare (bit 0),
// func (1-3), update (4)
PPC_OVERRIDE(GXPokeZMode)
{
    if (!PokeNative(ctx, s_pokeZMode, GameAddr(GA::GXPokeZMode), kPokeZMode, 1, "GXPokeZMode"))
    {
        PPC_ORIGINAL(GXPokeZMode);
        return;
    }
    uint32_t v = ((Arg(ctx, 0) & 0xFF) & ~0x0Eu) | ((Arg(ctx, 1) << 1) & ~1u);
    v = (v & ~0x10u) | ((Arg(ctx, 2) << 4) & 0xFF0u);
    PE_Write16(0x00, (uint16_t)v);
}

// ---- The CPU's accesses of the embedded frame buffer: GXPokeARGB(u16 x, u16 y, u32 color),
// GXPokeZ(u16 x, u16 y, u32 z), GXPeekARGB(u16 x, u16 y, u32* color), GXPeekZ(u16 x, u16 y,
// u32* z). Each builds the EFB address from x and y (0xC8000000 | x << 2 | y << 12, plus
// 0x400000 for depth) and makes one load or store there, which went through the hardware
// register dispatch (hw/mmio.cpp) and counted as "hw EFB" in the native report. 4x4 Evolution 2
// blacks its "Licensed by Nintendo" screen with GXPokeARGB pixel by pixel every frame of it: x
// 0-511, y 0-447 (640 x 0.8, 480 x 0.9333), 229,376 calls a frame (fn_80135DD4), 58 million in
// a boot. Natively the same address goes straight to the renderer's EFB access (gx/renderer.cpp
// EFB_Write32 / EFB_Read32, which gather the pokes and draw them in one go, as Dolphin's
// FramebufferManager::PokeEFB batches them). Their code is the same in every GameCube build of
// the hub (tools/sdk_libs.py EXACT), checked by hash here; another function by that name
// stays the game's.
namespace {
constexpr CodeShape kPeekARGB(9, "", 0xc79e5209bd8d0b7b, 0xf4704dc079360efd);
constexpr CodeShape kPokeARGB(8, "", 0x889492c291fba6ac, 0xa82ae3cb2082b005);
constexpr CodeShape kPeekZ(10, "", 0x4179f6c83f043bd1, 0x2a9e924212e93790);
constexpr CodeShape kPokeZ(9, "", 0xbad790d485b1ea9f, 0xf830abf51f9c76bf);

int s_peekArgb = -1, s_pokeArgb = -1, s_peekZ = -1, s_pokeZ = -1;   // -1: not checked; 0: not the SDK's code; 1: it is

// One function's check, once
bool EfbFnReady(int& state, uint32_t f, const CodeShape& code, const char* name)
{
    if (state < 0)
    {
        state = f != 0 && CodeIs(f, code, Code32);
        LOG_INFO("native GX: {} {}", name, state ? "natively" : "stays the game's (not the SDK's code)");
    }
    return state == 1;
}

// The address the SDK's code builds from x and y, bit for bit: the EFB's base, x << 2 (10 bits)
// and y << 12 (16 bits). Returned before its last step, bits 22-23 cleared, which the callers
// make: the colour functions leave this value in r0
uint32_t EfbXY(uint32_t x, uint32_t y) { return 0xC8000000u | ((x << 2) & 0xFFCu) | ((y << 12) & 0x0FFFF000u); }

// One access as the game's lwz / stw makes it: the EFB's range to the renderer directly; a y
// past 4095 leaves it (the address runs into the registers' range), which goes the generic way
void EfbStore(uint8_t* base, uint32_t ea, uint32_t v)
{
    if (ea < 0xCC000000u) EFB_Write32(ea, v);
    else st32(base, ea, v);
}
uint32_t EfbLoad(uint8_t* base, uint32_t ea) { return ea < 0xCC000000u ? EFB_Read32(ea) : ld32(base, ea); }
}

PPC_OVERRIDE(GXPokeARGB)
{
    if (!EfbFnReady(s_pokeArgb, GameAddr(GA::GXPokeARGB), kPokeARGB, "GXPokeARGB"))
    {
        PPC_ORIGINAL(GXPokeARGB);
        return;
    }
    const uint32_t r0 = EfbXY((uint32_t)ctx.r[3], (uint32_t)ctx.r[4]);
    const uint32_t ea = r0 & ~0x00C00000u;
    EfbStore(base, ea, (uint32_t)ctx.r[5]);
    ctx.r[0] = r0;   // (what the game's code leaves in r0 and r3)
    ctx.r[3] = ea;
}

PPC_OVERRIDE(GXPokeZ)
{
    if (!EfbFnReady(s_pokeZ, GameAddr(GA::GXPokeZ), kPokeZ, "GXPokeZ"))
    {
        PPC_ORIGINAL(GXPokeZ);
        return;
    }
    const uint32_t r0 = EfbXY((uint32_t)ctx.r[3], (uint32_t)ctx.r[4]) & ~0x00C00000u;
    const uint32_t ea = r0 | 0x00400000u;   // (oris r3,r0,0x40: the depth half)
    EfbStore(base, ea, (uint32_t)ctx.r[5]);
    ctx.r[0] = r0;
    ctx.r[3] = ea;
}

// The peeks store the value through the pointer in r5 (a paging game's virtual one looked up; one
// that can't be reached now runs the game's own code)
PPC_OVERRIDE(GXPeekARGB)
{
    Places place{ ctx };
    const uint32_t out = place((uint32_t)ctx.r[5], 4, true);
    if (!EfbFnReady(s_peekArgb, GameAddr(GA::GXPeekARGB), kPeekARGB, "GXPeekARGB") || !place.ok)
    {
        PPC_ORIGINAL(GXPeekARGB);
        return;
    }
    const uint32_t ea = EfbXY((uint32_t)ctx.r[3], (uint32_t)ctx.r[4]) & ~0x00C00000u;
    const uint32_t v = EfbLoad(base, ea);
    Write32(out, v);
    ctx.r[0] = v;   // (lwz r0,0(r3): the code leaves the value in r0, the address in r3)
    ctx.r[3] = ea;
}

PPC_OVERRIDE(GXPeekZ)
{
    Places place{ ctx };
    const uint32_t out = place((uint32_t)ctx.r[5], 4, true);
    if (!EfbFnReady(s_peekZ, GameAddr(GA::GXPeekZ), kPeekZ, "GXPeekZ") || !place.ok)
    {
        PPC_ORIGINAL(GXPeekZ);
        return;
    }
    const uint32_t ea = (EfbXY((uint32_t)ctx.r[3], (uint32_t)ctx.r[4]) & ~0x00C00000u) | 0x00400000u;
    const uint32_t v = EfbLoad(base, ea);
    Write32(out, v);
    ctx.r[0] = v;
    ctx.r[3] = ea;
}

// ---- XDFifoWrapCheck: Pokemon XD's own check of its CPU FIFO (the game's code, Genius
// Sonority's, not the SDK's: its messages are "fifo wrap check flag failure!" and the FIFO's
// pointers; 802AAD5C in GXXE01, named by its code: tools/sdk_libs.py EXACT). Called about 2,500
// times a second (from three of the game's functions), each a read of the PI's CPU FIFO write
// pointer (0xCC003014) through the game's code: most of Pokemon XD's PI 2,876 accesses a second.
// What it does, with obj its FIFO record (a small-data pointer; the GXFifoObj at obj+8):
//   if its "off" flag is 1 or there is no record: nothing;
//   GXSaveCPUFifo(fifo); the PI's write pointer: if its wrap bit (0x04000000) is set, the
//   CPU FIFO set to another one and back (GXSetCPUFifo twice: the PI's FIFO registers written
//   again, the write pointer with them) and the record's wrap count (+0xAC) up by one;
//   the bytes used since its start (+0x88) counting the wraps (+0x04 the FIFO's size) into
//   +0xB4, the most so far into +0xB8, an overflow flag (+0xAE) when it is the FIFO's size or
//   more (a pointer behind the start with no wrap counted: the four messages, then one counted);
//   then its wait (a gather pipe sync, a timer started on its stack, a step called until the
//   GP's distance, read from the FIFO object, is under its high watermark, not at all when the
//   record's +0x54 is 1; the timer ended).
// Natively the same, step by step, with the game's own functions called where it calls them
// and the write pointer read from the runtime (PI_Read32, as the GX natives above; the runtime's
// PI never sets the wrap bit, gx_fifo.cpp AdvanceWptr, so its wrap path doesn't run here). Checked
// by hash (small-data offsets, the messages' address and the calls masked: another
// release of the game); anything else stays the game's.
namespace {
constexpr CodeShape kXdFifoCheck(137,
    "2h 6h 9h 12h 18b 26-27b 29b 60b 65b 70b 75b 96b 98b 101b 128b", 0x0ed6bb9752405cb7, 0xb56d3657f023ab49);
struct
{
    bool scanned = false, ok = false;
    int32_t off = 0, record = 0;   // small data: the "off" flag and the record's pointer
    uint32_t text = 0;             // the messages (lis/addi at words 2 and 6; at +0x7C, +0x9C, +0xB4, +0xCC)
    // the functions it calls (by the bl's word): GXSaveCPUFifo (18), the other FIFO's getter (26),
    // GXSetCPUFifo (27, 29), its report printf (60...), the gather pipe sync (96), the timer's
    // start, step and end (98, 101, 128)
    uint32_t saveCpu = 0, otherFifo = 0, setCpu = 0, report = 0, pipeSync = 0, timerStart = 0, timerStep = 0, timerEnd = 0;
    bool saidOk = false, saidNo = false;   // (which way a call went, logged: XdFifoDirect)
} s_xdFifo;

void ScanXdFifoCheck(uint32_t f)
{
    s_xdFifo.scanned = true;
    if (!CodeIs(f, kXdFifoCheck, Code32))
    {
        LOG_INFO("native GX: Pokemon XD's FIFO wrap check stays the game's (not its code at {:08x})", f);
        return;
    }
    const auto bl = [&](uint32_t i) { return BranchTarget(f + 4 * i); };
    s_xdFifo.off = Sda(f + 4 * 9);
    s_xdFifo.record = Sda(f + 4 * 12);
    s_xdFifo.text = LisAddi(f + 4 * 2, f + 4 * 6);
    s_xdFifo.saveCpu = bl(18);
    s_xdFifo.otherFifo = bl(26);
    s_xdFifo.setCpu = bl(27);
    s_xdFifo.report = bl(60);
    s_xdFifo.pipeSync = bl(96);
    s_xdFifo.timerStart = bl(98);
    s_xdFifo.timerStep = bl(101);
    s_xdFifo.timerEnd = bl(128);
    // (the same function at each of its other calls, as the code says)
    s_xdFifo.ok = bl(29) == s_xdFifo.setCpu && bl(65) == s_xdFifo.report && bl(70) == s_xdFifo.report &&
                  bl(75) == s_xdFifo.report;
    LOG_INFO("native GX: Pokemon XD's FIFO wrap check {}", s_xdFifo.ok ? "natively" : "stays the game's (its calls differ)");
}

// A game function called from here with up to three arguments and its stack pointer at sp (below
// this function's frame); CR1's EQ bit cleared first, as the game's crxor 6,6,6 does before a
// variadic call (no float arguments). Its result (r3)
uint32_t CallXd(PPCContext& ctx, uint8_t* base, uint32_t fn, uint32_t sp, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0)
{
    const uint32_t lr = ctx.lr, r1 = (uint32_t)ctx.r[1];
    ctx.r[1] = sp;
    ctx.r[3] = a;
    ctx.r[4] = b;
    ctx.r[5] = c;
    ctx.cr[6] = 0;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, fn);
    ctx.lr = lr;
    ctx.r[1] = r1;
    return (uint32_t)ctx.r[3];
}

// Pokemon XD pages memory (Dolphin's MMU setting), so the functions called here can page fault and
// its pager can move pages while the native is under way, with no way back to the game's code by then.
// Everything the native touches itself has to be reached without the page table, as in EndDlDirect:
// its two small-data words, the record (to +0xBA) and the stack frame. True: natively; obj the
// record, 0 when there is nothing to do.
bool XdFifoDirect(const PPCContext& ctx, uint32_t& obj)
{
    const uint32_t r13 = (uint32_t)ctx.r[13], sp = (uint32_t)ctx.r[1] - 48;
    bool ok = DirectRange(r13 + s_xdFifo.off, 4) && DirectRange(r13 + s_xdFifo.record, 4) && DirectRange(sp, 48);
    uint32_t record = 0;
    obj = 0;
    if (ok)
    {
        // (cmpwi r0,1: the flag; cmplwi r31,0: the record)
        if (Read32(r13 + s_xdFifo.off) == 1) return true;
        record = Read32(r13 + s_xdFifo.record);
        if (!record) return true;
        ok = DirectRange(record, 0xBC);
        if (ok) obj = record;
    }
    bool& said = ok ? s_xdFifo.saidOk : s_xdFifo.saidNo;
    if (!said)
    {
        said = true;
        LOG_INFO("native GX: Pokemon XD's FIFO wrap check {} (stack {:08x}, record {:08x})",
                 ok ? "runs natively" : "is the game's own this time: an address it touches is translated", sp, record);
    }
    return ok;
}
} // namespace

// void XDFifoWrapCheck(void)
PPC_OVERRIDE(XDFifoWrapCheck)
{
    if (!s_xdFifo.scanned) ScanXdFifoCheck(GameAddr(GA::XDFifoWrapCheck));
    uint32_t obj = 0;
    if (!s_xdFifo.ok || !XdFifoDirect(ctx, obj))   // (before anything is done)
    {
        PPC_ORIGINAL(XDFifoWrapCheck);
        return;
    }
    if (!obj) return;
    const uint32_t fifo = obj + 8;
    // its stack frame (stwu r1,-48(r1): the back chain), for the timer it keeps at sp+12
    const uint32_t sp = (uint32_t)ctx.r[1] - 48;
    Write32(sp, (uint32_t)ctx.r[1]);
    const uint32_t timer = sp + 12;

    CallXd(ctx, base, s_xdFifo.saveCpu, sp, fifo);   // GXSaveCPUFifo(fifo)
    const bool wrapped = (PI_Read32(0x14) >> 26) & 1;   // (rlwinm r28,r0,6,31,31: the wrap bit)
    if (wrapped)
    {
        // the CPU FIFO set elsewhere and back: GXSetCPUFifo(other()); GXSetCPUFifo(fifo)
        CallXd(ctx, base, s_xdFifo.setCpu, sp, CallXd(ctx, base, s_xdFifo.otherFifo, sp));
        CallXd(ctx, base, s_xdFifo.setCpu, sp, fifo);
        Write16(obj + 0xAC, (uint16_t)(Read16(obj + 0xAC) + 1));
    }
    // the bytes used since the start (all 32-bit unsigned, as mullw/add/subf)
    uint32_t used = 0;
    if (const uint32_t start = Read32(obj + 0x88))
    {
        const uint32_t w = Read32(obj + 0x20);   // (the FIFO object's write pointer, as GXSaveCPUFifo left it)
        if (w >= start)
            used = (w - start) + (uint32_t)Read16(obj + 0xAC) * Read32(obj + 4);
        else
        {
            used = (Read32(obj) + Read32(obj + 4) - start) + (w - Read32(obj));
            if (!Read16(obj + 0xAC))
            {
                // behind its start with no wrap counted: its four messages, then one wrap counted
                CallXd(ctx, base, s_xdFifo.report, sp, s_xdFifo.text + 0x7C);
                CallXd(ctx, base, s_xdFifo.report, sp, s_xdFifo.text + 0x9C, Read32(obj), Read32(obj + 4));
                CallXd(ctx, base, s_xdFifo.report, sp, s_xdFifo.text + 0xB4, Read32(obj + 0x88), w);
                CallXd(ctx, base, s_xdFifo.report, sp, s_xdFifo.text + 0xCC, PI_Read32(0x14));
                Write16(obj + 0xAC, (uint16_t)(Read16(obj + 0xAC) + 1));
            }
            used += ((uint32_t)Read16(obj + 0xAC) - 1) * Read32(obj + 4);
        }
    }
    Write32(obj + 0xB4, used);
    if (Read32(obj + 0xB4) > Read32(obj + 0xB8)) Write32(obj + 0xB8, Read32(obj + 0xB4));   // (the most so far)
    if (Read32(obj + 0xB4) >= Read32(obj + 4)) Write16(obj + 0xAE, 1);                      // (overflowed)

    // its wait: the gather pipe synced, then the timer's step until the GP's distance is under the
    // high watermark (GXFifoObj +0x00 base, +0x04 end, +0x0C high watermark, +0x14 read pointer,
    // +0x18 write pointer: obj+8 on), or not at all when +0x54 is 1
    CallXd(ctx, base, s_xdFifo.pipeSync, sp, Read32(obj + 0xB4));
    CallXd(ctx, base, s_xdFifo.timerStart, sp, timer);
    const auto over = [&] {
        if (Read32(obj + 0x54) == 1) return false;
        const uint32_t w = Read32(obj + 0x20), r = Read32(obj + 0x1C);
        const uint32_t count = w >= r ? w - r : (Read32(obj + 0x0C) - r) + (w - Read32(obj + 0x08));
        return count >= Read32(obj + 0x14);
    };
    while (over()) CallXd(ctx, base, s_xdFifo.timerStep, sp, timer);
    CallXd(ctx, base, s_xdFifo.timerEnd, sp, timer);
}

// Another program in main.dol's place (game_addrs.h): its GX functions are checked again (the
// GPU timing state stays: it is about the GPU, not the game's code)
ON_PROGRAM_SWITCH(NativeGxProgramSwitched)
{
    s_peekArgb = s_pokeArgb = s_peekZ = s_pokeZ = -1;
    s_clearMetric = -1;
    s_clearMetricReg = 0;
    s_pixMetric = s_memMetric = s_vcMetric = s_memClear = s_gpMetric = MetricFn{};
    s_gpGxData = 0;
    s_gpPerf0 = s_gpPerf1 = s_gpTable = 0;
    s_setMetric = SetMetricFn{};
    s_bpEnable = s_bpDisable = BreakPtVars{};
}

// Another program in main.dol's place (game_addrs.h): its GX status and FIFO functions are checked again there, not
// called at the old program's addresses
ON_PROGRAM_SWITCH(NativeGxFifoProgramSwitched)
{
    s_shadow = decltype(s_shadow){};
    s_fifoPtrs = decltype(s_fifoPtrs){};
    s_gpf = decltype(s_gpf){};
    s_cpf = decltype(s_cpf){};
    s_save = decltype(s_save){};
    s_saveGp = decltype(s_saveGp){};
    s_saveCpu = decltype(s_saveCpu){};
    s_endDl = decltype(s_endDl){};
    s_redirect = s_restore = GatherPipeVars{};
    // (the pixel engine pokes: checked again at the new program's addresses)
    for (PokeFn* p : { &s_pokeAlphaMode, &s_pokeAlphaRead, &s_pokeAlphaUpdate, &s_pokeBlendMode, &s_pokeColorUpdate,
                       &s_pokeDstAlpha, &s_pokeDither, &s_pokeZMode })
        *p = PokeFn{};
    s_xdFifo = decltype(s_xdFifo){};
}
