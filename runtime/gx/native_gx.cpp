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

// A guest address the native code can write: as it is when Direct; in a paging game, the
// address its virtual one maps to, looked up as its generated code does (ppc_mmu_translate:
// a page not in yet is a DSI its own handler fills in, as when the game's code makes the
// access). 0 when it can't be reached (a game that doesn't page: the caller runs the game's own).
uint32_t Ea(PPCContext& ctx, uint8_t* base, uint32_t a, bool write)
{
    if (Direct(a)) return a;
    return g_mmuGame ? ppc_mmu_translate(ctx, base, a, write ? 1 : 0) : 0;
}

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
    // (Rogue Leader passes pointers into its virtual memory: its stack. Each GXBool is looked up
    // on its own, as the game's stb would; it called this some 65,000 times in 45 s)
    if (!s_shadow.ok || (!g_mmuGame && (!Direct((uint32_t)ctx.r[3]) || !Direct((uint32_t)ctx.r[7]))))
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
        Write8(Ea(ctx, base, (uint32_t)ctx.r[3 + i], true), (uint8_t)((st >> i) & 1));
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
// (57 command-processor writes a second). Four words: "lwz r3,__cpReg(r13); li r0,4; sth
// r0,4(r3); blr", checked word for word with the small-data offset masked; done natively only
// while that small-data word holds the CP's register base, as GXInit sets it (so a lookalike
// that stores 4 somewhere else stays the game's code).
namespace {
const uint32_t kClearGPMetric[][2] = { { 0x806D0000, 0xFFFF0000 }, { 0x38000004, ~0u }, { 0xB0030004, ~0u }, { 0x4E800020, ~0u } };
int s_clearMetric = -1;   // -1: not checked yet; 0: not the SDK's code; 1: it is
int32_t s_clearMetricReg = 0;   // the small-data offset of __cpReg
}

PPC_OVERRIDE(GXClearGPMetric)
{
    if (s_clearMetric < 0)
    {
        const uint32_t f = GameAddr(GA::GXClearGPMetric);
        s_clearMetric = 1;
        for (uint32_t i = 0; i < std::size(kClearGPMetric); i++)
            if ((Read32(f + 4 * i) & kClearGPMetric[i][1]) != kClearGPMetric[i][0])
                s_clearMetric = 0;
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
// stored. Their code is the same in both (named by it: tools/sdk_libs.py EXACT): checked word for
// word, the small-data offset of the register base masked, and done natively only while that
// small-data word holds the device's base (so another function with the same code stays the game's).
namespace {
const uint32_t kReadPixMetric[][2] = {
    { 0x812D0000, 0xFFFF0000 }, { 0x3989001A, ~0u }, { 0xA149001A, ~0u }, { 0x39690018, ~0u }, { 0x7D405378, ~0u },
    { 0xA12B0000, ~0u }, { 0xA14C0000, ~0u }, { 0x7C0A0040, ~0u }, { 0x4082FFF0, ~0u }, { 0x5540801E, ~0u },
    { 0x7C004B78, ~0u }, { 0x5400103A, ~0u }, { 0x90030000, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x3963001E, ~0u },
    { 0xA123001E, ~0u }, { 0x3943001C, ~0u }, { 0x7D204B78, ~0u }, { 0xA06A0000, ~0u }, { 0xA12B0000, ~0u },
    { 0x7C090040, ~0u }, { 0x4082FFF0, ~0u }, { 0x5520801E, ~0u }, { 0x7C001B78, ~0u }, { 0x5400103A, ~0u },
    { 0x90040000, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x39430022, ~0u }, { 0xA0830022, ~0u }, { 0x39230020, ~0u },
    { 0x7C802378, ~0u }, { 0xA0690000, ~0u }, { 0xA08A0000, ~0u }, { 0x7C040040, ~0u }, { 0x4082FFF0, ~0u },
    { 0x5480801E, ~0u }, { 0x7C001B78, ~0u }, { 0x5400103A, ~0u }, { 0x90050000, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x39230026, ~0u }, { 0xA0830026, ~0u }, { 0x38A30024, ~0u }, { 0x7C802378, ~0u }, { 0xA0650000, ~0u },
    { 0xA0890000, ~0u }, { 0x7C040040, ~0u }, { 0x4082FFF0, ~0u }, { 0x5480801E, ~0u }, { 0x7C001B78, ~0u },
    { 0x5400103A, ~0u }, { 0x90060000, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x38C3002A, ~0u }, { 0xA083002A, ~0u },
    { 0x38A30028, ~0u }, { 0x7C802378, ~0u }, { 0xA0650000, ~0u }, { 0xA0860000, ~0u }, { 0x7C040040, ~0u },
    { 0x4082FFF0, ~0u }, { 0x5480801E, ~0u }, { 0x7C001B78, ~0u }, { 0x5400103A, ~0u }, { 0x90070000, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0x38C3002E, ~0u }, { 0xA083002E, ~0u }, { 0x38A3002C, ~0u }, { 0x7C802378, ~0u },
    { 0xA0650000, ~0u }, { 0xA0860000, ~0u }, { 0x7C040040, ~0u }, { 0x4082FFF0, ~0u }, { 0x5480801E, ~0u },
    { 0x7C001B78, ~0u }, { 0x90080000, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kReadMemMetric[][2] = {
    { 0x9421FFA0, ~0u }, { 0x93E1005C, ~0u }, { 0x93C10058, ~0u }, { 0x93A10054, ~0u }, { 0x93810050, ~0u },
    { 0x81810068, ~0u }, { 0x8161006C, ~0u }, { 0x83AD0000, 0xFFFF0000 }, { 0x3B9D0032, ~0u }, { 0xA3DD0032, ~0u },
    { 0x3BBD0034, ~0u }, { 0x7FC0F378, ~0u }, { 0xA3FD0000, ~0u }, { 0xA3DC0000, ~0u }, { 0x7C1E0040, ~0u },
    { 0x4082FFF0, ~0u }, { 0x57C0801E, ~0u }, { 0x7C00FB78, ~0u }, { 0x90030000, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x3B830036, ~0u }, { 0xA3C30036, ~0u }, { 0x3BA30038, ~0u }, { 0x7FC0F378, ~0u }, { 0xA07D0000, ~0u },
    { 0xA3DC0000, ~0u }, { 0x7C1E0040, ~0u }, { 0x4082FFF0, ~0u }, { 0x57C0801E, ~0u }, { 0x7C001B78, ~0u },
    { 0x90040000, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x3B83003A, ~0u }, { 0xA083003A, ~0u }, { 0x3BA3003C, ~0u },
    { 0x7C802378, ~0u }, { 0xA07D0000, ~0u }, { 0xA09C0000, ~0u }, { 0x7C040040, ~0u }, { 0x4082FFF0, ~0u },
    { 0x5480801E, ~0u }, { 0x7C001B78, ~0u }, { 0x90050000, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x3B83003E, ~0u },
    { 0xA083003E, ~0u }, { 0x38A30040, ~0u }, { 0x7C802378, ~0u }, { 0xA0650000, ~0u }, { 0xA09C0000, ~0u },
    { 0x7C040040, ~0u }, { 0x4082FFF0, ~0u }, { 0x5480801E, ~0u }, { 0x7C001B78, ~0u }, { 0x90060000, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0x38C30042, ~0u }, { 0xA0830042, ~0u }, { 0x38A30044, ~0u }, { 0x7C802378, ~0u },
    { 0xA0650000, ~0u }, { 0xA0860000, ~0u }, { 0x7C040040, ~0u }, { 0x4082FFF0, ~0u }, { 0x5480801E, ~0u },
    { 0x7C001B78, ~0u }, { 0x90070000, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x38C30046, ~0u }, { 0xA0830046, ~0u },
    { 0x38A30048, ~0u }, { 0x7C802378, ~0u }, { 0xA0650000, ~0u }, { 0xA0860000, ~0u }, { 0x7C040040, ~0u },
    { 0x4082FFF0, ~0u }, { 0x5480801E, ~0u }, { 0x7C001B78, ~0u }, { 0x90080000, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x38C3004A, ~0u }, { 0xA083004A, ~0u }, { 0x38A3004C, ~0u }, { 0x7C802378, ~0u }, { 0xA0650000, ~0u },
    { 0xA0860000, ~0u }, { 0x7C040040, ~0u }, { 0x4082FFF0, ~0u }, { 0x5480801E, ~0u }, { 0x7C001B78, ~0u },
    { 0x90090000, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x38C3004E, ~0u }, { 0xA083004E, ~0u }, { 0x38A30050, ~0u },
    { 0x7C802378, ~0u }, { 0xA0650000, ~0u }, { 0xA0860000, ~0u }, { 0x7C040040, ~0u }, { 0x4082FFF0, ~0u },
    { 0x5480801E, ~0u }, { 0x7C001B78, ~0u }, { 0x900A0000, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x38C30052, ~0u },
    { 0xA0830052, ~0u }, { 0x38A30054, ~0u }, { 0x7C802378, ~0u }, { 0xA0650000, ~0u }, { 0xA0860000, ~0u },
    { 0x7C040040, ~0u }, { 0x4082FFF0, ~0u }, { 0x5480801E, ~0u }, { 0x7C001B78, ~0u }, { 0x900C0000, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0x38C30056, ~0u }, { 0xA0830056, ~0u }, { 0x38A30058, ~0u }, { 0x7C802378, ~0u },
    { 0xA0650000, ~0u }, { 0xA0860000, ~0u }, { 0x7C040040, ~0u }, { 0x4082FFF0, ~0u }, { 0x5480801E, ~0u },
    { 0x7C001B78, ~0u }, { 0x900B0000, ~0u }, { 0x83E1005C, ~0u }, { 0x83C10058, ~0u }, { 0x83A10054, ~0u },
    { 0x83810050, ~0u }, { 0x38210060, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kReadVCacheMetric[][2] = {
    { 0x80CD0000, 0xFFFF0000 }, { 0x39260052, ~0u }, { 0xA0E60052, ~0u }, { 0x39060050, ~0u }, { 0x7CE03B78, ~0u },
    { 0xA0C80000, ~0u }, { 0xA0E90000, ~0u }, { 0x7C070040, ~0u }, { 0x4082FFF0, ~0u }, { 0x54E0801E, ~0u },
    { 0x7C003378, ~0u }, { 0x90030000, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x39030056, ~0u }, { 0xA0C30056, ~0u },
    { 0x38E30054, ~0u }, { 0x7CC03378, ~0u }, { 0xA0670000, ~0u }, { 0xA0C80000, ~0u }, { 0x7C060040, ~0u },
    { 0x4082FFF0, ~0u }, { 0x54C0801E, ~0u }, { 0x7C001B78, ~0u }, { 0x90040000, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x38E3005A, ~0u }, { 0xA083005A, ~0u }, { 0x38C30058, ~0u }, { 0x7C802378, ~0u }, { 0xA0660000, ~0u },
    { 0xA0870000, ~0u }, { 0x7C040040, ~0u }, { 0x4082FFF0, ~0u }, { 0x5480801E, ~0u }, { 0x7C001B78, ~0u },
    { 0x90050000, ~0u }, { 0x4E800020, ~0u } };

// One reader's check, once: its words, and the small-data offset of its register base (word sdaAt)
struct MetricFn
{
    int state = -1;   // -1: not checked; 0: not the SDK's code; 1: it is
    int32_t base = 0;
};
MetricFn s_pixMetric, s_memMetric, s_vcMetric;

bool MetricReady(MetricFn& m, PPCContext& ctx, uint32_t f, const uint32_t (*table)[2], size_t n, uint32_t sdaAt,
                 uint32_t want, const char* name)
{
    if (m.state < 0)
    {
        m.state = f != 0;
        for (uint32_t i = 0; m.state && i < n; i++)
            if ((Read32(f + 4 * i) & table[i][1]) != table[i][0]) m.state = 0;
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
    if (!MetricReady(s_pixMetric, ctx, GameAddr(GA::GXReadPixMetric), kReadPixMetric, std::size(kReadPixMetric), 0,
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
    if (!MetricReady(s_memMetric, ctx, GameAddr(GA::GXReadMemMetric), kReadMemMetric, std::size(kReadMemMetric), 7,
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
    if (!MetricReady(s_vcMetric, ctx, GameAddr(GA::GXReadVCacheMetric), kReadVCacheMetric, std::size(kReadVCacheMetric),
                     0, 0xCC000000, "GXReadVCacheMetric"))
    {
        PPC_ORIGINAL(GXReadVCacheMetric);
        return;
    }
    for (uint32_t i = 0; i < 3; i++) Write32((uint32_t)ctx.r[3 + i], Counter(CP_Read16, 0x52 + 4 * i, 0x50 + 4 * i));
}

// void GXClearMemMetric(void): the memory interface's ten counters zeroed (both halves, in the
// SDK's order: its sth words' offsets, from the table)
namespace {
const uint32_t kClearMemMetric[][2] = {
    { 0x806D0000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0xB0030032, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB0030034, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0xB0030036, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB0030038, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0xB003003C, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB003003A, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB0030040, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0xB003003E, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB0030044, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0xB0030042, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB0030048, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB0030046, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0xB003004C, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB003004A, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0xB0030050, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB003004E, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB0030054, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0xB0030052, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB0030058, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0xB0030056, ~0u }, { 0x4E800020, ~0u } };
MetricFn s_memClear;
}

PPC_OVERRIDE(GXClearMemMetric)
{
    if (!MetricReady(s_memClear, ctx, GameAddr(GA::GXClearMemMetric), kClearMemMetric, std::size(kClearMemMetric), 0,
                     0xCC004000, "GXClearMemMetric"))
    {
        PPC_ORIGINAL(GXClearMemMetric);
        return;
    }
    for (const auto& w : kClearMemMetric)
        if ((w[0] & 0xFFFF0000) == 0xB0030000) MI_Write16(w[0] & 0xFFFF, 0);   // (sth r0,off(r3))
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
const uint32_t kReadGPMetric[][2] = {
    { 0x814D0000, 0xFFFF0000 }, { 0x390A0042, ~0u }, { 0xA0CA0042, ~0u }, { 0x38EA0040, ~0u }, { 0x7CC03378, ~0u },
    { 0xA0A70000, ~0u }, { 0xA0C80000, ~0u }, { 0x7C060040, ~0u }, { 0x4082FFF0, ~0u }, { 0x54C0801E, ~0u },
    { 0x7C062B78, ~0u }, { 0x392A0046, ~0u }, { 0xA0EA0046, ~0u }, { 0x390A0044, ~0u }, { 0x7CE03B78, ~0u },
    { 0xA0A80000, ~0u }, { 0xA0E90000, ~0u }, { 0x7C070040, ~0u }, { 0x4082FFF0, ~0u }, { 0x54E0801E, ~0u },
    { 0x7C072B78, ~0u }, { 0x396A004A, ~0u }, { 0xA10A004A, ~0u }, { 0x392A0048, ~0u }, { 0x7D004378, ~0u },
    { 0xA0A90000, ~0u }, { 0xA10B0000, ~0u }, { 0x7C080040, ~0u }, { 0x4082FFF0, ~0u }, { 0x5500801E, ~0u },
    { 0x7C082B78, ~0u }, { 0x396A004E, ~0u }, { 0xA12A004E, ~0u }, { 0x394A004C, ~0u }, { 0x7D204B78, ~0u },
    { 0xA0AA0000, ~0u }, { 0xA12B0000, ~0u }, { 0x7C090040, ~0u }, { 0x4082FFF0, ~0u }, { 0x5520801E, ~0u },
    { 0x7C092B78, ~0u }, { 0x80AD0000, 0xFFFF0000 }, { 0x8005059C, ~0u }, { 0x2C00000A, ~0u }, { 0x41820024, ~0u },
    { 0x40800010, ~0u }, { 0x2C000000, ~0u }, { 0x40800028, ~0u }, { 0x48000038, ~0u }, { 0x2C000023, ~0u },
    { 0x41820024, ~0u }, { 0x4080002C, ~0u }, { 0x48000014, ~0u }, { 0x1C0703E8, ~0u }, { 0x7C003396, ~0u },
    { 0x90030000, ~0u }, { 0x48000020, ~0u }, { 0x90C30000, ~0u }, { 0x48000018, ~0u }, { 0x38000000, ~0u },
    { 0x90030000, ~0u }, { 0x4800000C, ~0u }, { 0x38000000, ~0u }, { 0x90030000, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x800305A0, ~0u }, { 0x28000016, ~0u }, { 0x41810090, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 },
    { 0x5400103A, ~0u }, { 0x7C03002E, ~0u }, { 0x7C0903A6, ~0u }, { 0x4E800420, ~0u }, { 0x5520103A, ~0u },
    { 0x90040000, ~0u }, { 0x4E800020, ~0u }, { 0x5520083C, ~0u }, { 0x7C080214, ~0u }, { 0x90040000, ~0u },
    { 0x4E800020, ~0u }, { 0x1C680003, ~0u }, { 0x5520103A, ~0u }, { 0x7C030214, ~0u }, { 0x90040000, ~0u },
    { 0x4E800020, ~0u }, { 0x1C680005, ~0u }, { 0x1C090006, ~0u }, { 0x7C030214, ~0u }, { 0x90040000, ~0u },
    { 0x4E800020, ~0u }, { 0x1C680007, ~0u }, { 0x55201838, ~0u }, { 0x7C030214, ~0u }, { 0x90040000, ~0u },
    { 0x4E800020, ~0u }, { 0x91240000, ~0u }, { 0x4E800020, ~0u }, { 0x91040000, ~0u }, { 0x4E800020, ~0u },
    { 0x38000000, ~0u }, { 0x90040000, ~0u }, { 0x4E800020, ~0u }, { 0x38000000, ~0u }, { 0x90040000, ~0u },
    { 0x4E800020, ~0u } };
MetricFn s_gpMetric;
int32_t s_gpGxData = 0;   // __GXData's small-data offset
uint32_t s_gpPerf0 = 0, s_gpPerf1 = 0, s_gpTable = 0;
}

PPC_OVERRIDE(GXReadGPMetric)
{
    const uint32_t f = GameAddr(GA::GXReadGPMetric);
    if (!MetricReady(s_gpMetric, ctx, f, kReadGPMetric, std::size(kReadGPMetric), 0, 0xCC000000, "GXReadGPMetric"))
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
// word for word, with __GXData's small-data base and offset (r13 or r2 by game: the same in all
// five loads), __cpReg's small-data offset and the jump tables' addresses masked. Each jump
// table entry must land on one of the function's own case blocks (MetricBlockAt); each case's
// command is read from the checked words. Done natively only while __cpReg holds the CP's base
// and __GXData is reached without the MMU; another build keeps the game's own.
namespace {
const uint32_t kSetGPMetric[][2] = {
    { 0x80A00000, 0xFFE00000 }, { 0x8005059C, ~0u }, { 0x2C000022, ~0u }, { 0x4182002C, ~0u }, { 0x40800074, ~0u },
    { 0x2C00000B, ~0u }, { 0x40800010, ~0u }, { 0x2C000000, ~0u }, { 0x40800018, ~0u }, { 0x48000060, ~0u },
    { 0x2C00001B, ~0u }, { 0x40800044, ~0u }, { 0x48000028, ~0u }, { 0x48000050, ~0u }, { 0x38000010, ~0u },
    { 0x3CC0CC01, ~0u }, { 0x98068000, ~0u }, { 0x38A01006, ~0u }, { 0x38000000, ~0u }, { 0x90A68000, ~0u },
    { 0x90068000, ~0u }, { 0x48000030, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x98058000, ~0u },
    { 0x3C002300, ~0u }, { 0x90058000, ~0u }, { 0x48000018, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u },
    { 0x98058000, ~0u }, { 0x3C002400, ~0u }, { 0x90058000, ~0u }, { 0x80C00000, 0xFFE00000 }, { 0x800605A0, ~0u },
    { 0x2C000015, ~0u }, { 0x4182002C, ~0u }, { 0x4080007C, ~0u }, { 0x2C000009, ~0u }, { 0x40800010, ~0u },
    { 0x2C000000, ~0u }, { 0x40800018, ~0u }, { 0x48000068, ~0u }, { 0x2C000011, ~0u }, { 0x40800054, ~0u },
    { 0x48000020, ~0u }, { 0x48000058, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x98058000, ~0u },
    { 0x3C006700, ~0u }, { 0x90058000, ~0u }, { 0x48000040, ~0u }, { 0x80A605A4, ~0u }, { 0x38000000, ~0u },
    { 0x50052636, ~0u }, { 0x90A605A4, ~0u }, { 0x38000008, ~0u }, { 0x3CA0CC01, ~0u }, { 0x98058000, ~0u },
    { 0x38000020, ~0u }, { 0x98058000, ~0u }, { 0x800605A4, ~0u }, { 0x90058000, ~0u }, { 0x48000010, ~0u },
    { 0x80AD0000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0xB0050006, ~0u }, { 0x80A00000, 0xFFE00000 }, { 0x9065059C, ~0u },
    { 0x8005059C, ~0u }, { 0x28000023, ~0u }, { 0x4181041C, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 },
    { 0x5400103A, ~0u }, { 0x7C03002E, ~0u }, { 0x7C0903A6, ~0u }, { 0x4E800420, ~0u }, { 0x38000010, ~0u },
    { 0x3CA0CC01, ~0u }, { 0x98058000, ~0u }, { 0x38601006, ~0u }, { 0x38000273, ~0u }, { 0x90658000, ~0u },
    { 0x90058000, ~0u }, { 0x480003E4, ~0u }, { 0x38000010, ~0u }, { 0x3CA0CC01, ~0u }, { 0x98058000, ~0u },
    { 0x38601006, ~0u }, { 0x3800014A, ~0u }, { 0x90658000, ~0u }, { 0x90058000, ~0u }, { 0x480003C4, ~0u },
    { 0x38000010, ~0u }, { 0x3CA0CC01, ~0u }, { 0x98058000, ~0u }, { 0x38601006, ~0u }, { 0x3800016B, ~0u },
    { 0x90658000, ~0u }, { 0x90058000, ~0u }, { 0x480003A4, ~0u }, { 0x38000010, ~0u }, { 0x3CA0CC01, ~0u },
    { 0x98058000, ~0u }, { 0x38601006, ~0u }, { 0x38000084, ~0u }, { 0x90658000, ~0u }, { 0x90058000, ~0u },
    { 0x48000384, ~0u }, { 0x38000010, ~0u }, { 0x3CA0CC01, ~0u }, { 0x98058000, ~0u }, { 0x38601006, ~0u },
    { 0x380000C6, ~0u }, { 0x90658000, ~0u }, { 0x90058000, ~0u }, { 0x48000364, ~0u }, { 0x38000010, ~0u },
    { 0x3CA0CC01, ~0u }, { 0x98058000, ~0u }, { 0x38601006, ~0u }, { 0x38000210, ~0u }, { 0x90658000, ~0u },
    { 0x90058000, ~0u }, { 0x48000344, ~0u }, { 0x38000010, ~0u }, { 0x3CA0CC01, ~0u }, { 0x98058000, ~0u },
    { 0x38601006, ~0u }, { 0x38000252, ~0u }, { 0x90658000, ~0u }, { 0x90058000, ~0u }, { 0x48000324, ~0u },
    { 0x38000010, ~0u }, { 0x3CA0CC01, ~0u }, { 0x98058000, ~0u }, { 0x38601006, ~0u }, { 0x38000231, ~0u },
    { 0x90658000, ~0u }, { 0x90058000, ~0u }, { 0x48000304, ~0u }, { 0x38000010, ~0u }, { 0x3CA0CC01, ~0u },
    { 0x98058000, ~0u }, { 0x38601006, ~0u }, { 0x380001AD, ~0u }, { 0x90658000, ~0u }, { 0x90058000, ~0u },
    { 0x480002E4, ~0u }, { 0x38000010, ~0u }, { 0x3CA0CC01, ~0u }, { 0x98058000, ~0u }, { 0x38601006, ~0u },
    { 0x380001CE, ~0u }, { 0x90658000, ~0u }, { 0x90058000, ~0u }, { 0x480002C4, ~0u }, { 0x38000010, ~0u },
    { 0x3CA0CC01, ~0u }, { 0x98058000, ~0u }, { 0x38601006, ~0u }, { 0x38000021, ~0u }, { 0x90658000, ~0u },
    { 0x90058000, ~0u }, { 0x480002A4, ~0u }, { 0x38000010, ~0u }, { 0x3CA0CC01, ~0u }, { 0x98058000, ~0u },
    { 0x38601006, ~0u }, { 0x38000153, ~0u }, { 0x90658000, ~0u }, { 0x90058000, ~0u }, { 0x48000284, ~0u },
    { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x3C602301, ~0u }, { 0x98058000, ~0u }, { 0x3803AE7F, ~0u },
    { 0x90058000, ~0u }, { 0x48000268, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x3C602301, ~0u },
    { 0x98058000, ~0u }, { 0x38038E7F, ~0u }, { 0x90058000, ~0u }, { 0x4800024C, ~0u }, { 0x38000061, ~0u },
    { 0x3CA0CC01, ~0u }, { 0x3C602301, ~0u }, { 0x98058000, ~0u }, { 0x38039E7F, ~0u }, { 0x90058000, ~0u },
    { 0x48000230, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x3C602300, ~0u }, { 0x98058000, ~0u },
    { 0x38031E7F, ~0u }, { 0x90058000, ~0u }, { 0x48000214, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u },
    { 0x3C602301, ~0u }, { 0x98058000, ~0u }, { 0x3803AC3F, ~0u }, { 0x90058000, ~0u }, { 0x480001F8, ~0u },
    { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x3C602301, ~0u }, { 0x98058000, ~0u }, { 0x3803AC7F, ~0u },
    { 0x90058000, ~0u }, { 0x480001DC, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x3C602301, ~0u },
    { 0x98058000, ~0u }, { 0x3803ACBF, ~0u }, { 0x90058000, ~0u }, { 0x480001C0, ~0u }, { 0x38000061, ~0u },
    { 0x3CA0CC01, ~0u }, { 0x3C602301, ~0u }, { 0x98058000, ~0u }, { 0x3803ACFF, ~0u }, { 0x90058000, ~0u },
    { 0x480001A4, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x3C602301, ~0u }, { 0x98058000, ~0u },
    { 0x3803AD3F, ~0u }, { 0x90058000, ~0u }, { 0x48000188, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u },
    { 0x3C602301, ~0u }, { 0x98058000, ~0u }, { 0x3803AD7F, ~0u }, { 0x90058000, ~0u }, { 0x4800016C, ~0u },
    { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x3C602301, ~0u }, { 0x98058000, ~0u }, { 0x3803ADBF, ~0u },
    { 0x90058000, ~0u }, { 0x48000150, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x3C602301, ~0u },
    { 0x98058000, ~0u }, { 0x3803ADFF, ~0u }, { 0x90058000, ~0u }, { 0x48000134, ~0u }, { 0x38000061, ~0u },
    { 0x3CA0CC01, ~0u }, { 0x3C602301, ~0u }, { 0x98058000, ~0u }, { 0x3803AE3F, ~0u }, { 0x90058000, ~0u },
    { 0x48000118, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x3C602301, ~0u }, { 0x98058000, ~0u },
    { 0x3803A27F, ~0u }, { 0x90058000, ~0u }, { 0x480000FC, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u },
    { 0x3C602301, ~0u }, { 0x98058000, ~0u }, { 0x3803A67F, ~0u }, { 0x90058000, ~0u }, { 0x480000E0, ~0u },
    { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x3C602301, ~0u }, { 0x98058000, ~0u }, { 0x3803AA7F, ~0u },
    { 0x90058000, ~0u }, { 0x480000C4, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x3C602403, ~0u },
    { 0x98058000, ~0u }, { 0x3803C0C6, ~0u }, { 0x90058000, ~0u }, { 0x480000A8, ~0u }, { 0x38000061, ~0u },
    { 0x3CA0CC01, ~0u }, { 0x3C602403, ~0u }, { 0x98058000, ~0u }, { 0x3803C16B, ~0u }, { 0x90058000, ~0u },
    { 0x4800008C, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x3C602403, ~0u }, { 0x98058000, ~0u },
    { 0x3803C0E7, ~0u }, { 0x90058000, ~0u }, { 0x48000070, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u },
    { 0x3C602403, ~0u }, { 0x98058000, ~0u }, { 0x3803C108, ~0u }, { 0x90058000, ~0u }, { 0x48000054, ~0u },
    { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x3C602403, ~0u }, { 0x98058000, ~0u }, { 0x3803C129, ~0u },
    { 0x90058000, ~0u }, { 0x48000038, ~0u }, { 0x38000061, ~0u }, { 0x3CA0CC01, ~0u }, { 0x3C602403, ~0u },
    { 0x98058000, ~0u }, { 0x3803C14A, ~0u }, { 0x90058000, ~0u }, { 0x4800001C, ~0u }, { 0x38000061, ~0u },
    { 0x3CA0CC01, ~0u }, { 0x3C602403, ~0u }, { 0x98058000, ~0u }, { 0x3803C1AD, ~0u }, { 0x90058000, ~0u },
    { 0x80600000, 0xFFE00000 }, { 0x908305A0, ~0u }, { 0x800305A0, ~0u }, { 0x28000016, ~0u }, { 0x418102EC, ~0u },
    { 0x3C800000, 0xFFFF0000 }, { 0x38840000, 0xFFFF0000 }, { 0x5400103A, ~0u }, { 0x7C04002E, ~0u }, { 0x7C0903A6, ~0u },
    { 0x4E800420, ~0u }, { 0x38000061, ~0u }, { 0x3C80CC01, ~0u }, { 0x3C606700, ~0u }, { 0x98048000, ~0u },
    { 0x38030042, ~0u }, { 0x90048000, ~0u }, { 0x480002B8, ~0u }, { 0x38000061, ~0u }, { 0x3C80CC01, ~0u },
    { 0x3C606700, ~0u }, { 0x98048000, ~0u }, { 0x38030084, ~0u }, { 0x90048000, ~0u }, { 0x4800029C, ~0u },
    { 0x38000061, ~0u }, { 0x3C80CC01, ~0u }, { 0x3C606700, ~0u }, { 0x98048000, ~0u }, { 0x38030063, ~0u },
    { 0x90048000, ~0u }, { 0x48000280, ~0u }, { 0x38000061, ~0u }, { 0x3C80CC01, ~0u }, { 0x3C606700, ~0u },
    { 0x98048000, ~0u }, { 0x38030129, ~0u }, { 0x90048000, ~0u }, { 0x48000264, ~0u }, { 0x38000061, ~0u },
    { 0x3C80CC01, ~0u }, { 0x3C606700, ~0u }, { 0x98048000, ~0u }, { 0x38030252, ~0u }, { 0x90048000, ~0u },
    { 0x48000248, ~0u }, { 0x38000061, ~0u }, { 0x3C80CC01, ~0u }, { 0x3C606700, ~0u }, { 0x98048000, ~0u },
    { 0x38030021, ~0u }, { 0x90048000, ~0u }, { 0x4800022C, ~0u }, { 0x38000061, ~0u }, { 0x3C80CC01, ~0u },
    { 0x3C606700, ~0u }, { 0x98048000, ~0u }, { 0x3803014B, ~0u }, { 0x90048000, ~0u }, { 0x48000210, ~0u },
    { 0x38000061, ~0u }, { 0x3C80CC01, ~0u }, { 0x3C606700, ~0u }, { 0x98048000, ~0u }, { 0x3803018D, ~0u },
    { 0x90048000, ~0u }, { 0x480001F4, ~0u }, { 0x38000061, ~0u }, { 0x3C80CC01, ~0u }, { 0x3C606700, ~0u },
    { 0x98048000, ~0u }, { 0x380301CF, ~0u }, { 0x90048000, ~0u }, { 0x480001D8, ~0u }, { 0x38000061, ~0u },
    { 0x3C80CC01, ~0u }, { 0x3C606700, ~0u }, { 0x98048000, ~0u }, { 0x38030211, ~0u }, { 0x90048000, ~0u },
    { 0x480001BC, ~0u }, { 0x808305A4, ~0u }, { 0x38000002, ~0u }, { 0x50042636, ~0u }, { 0x908305A4, ~0u },
    { 0x38000008, ~0u }, { 0x3C80CC01, ~0u }, { 0x98048000, ~0u }, { 0x38000020, ~0u }, { 0x98048000, ~0u },
    { 0x800305A4, ~0u }, { 0x90048000, ~0u }, { 0x4800018C, ~0u }, { 0x808305A4, ~0u }, { 0x38000003, ~0u },
    { 0x50042636, ~0u }, { 0x908305A4, ~0u }, { 0x38000008, ~0u }, { 0x3C80CC01, ~0u }, { 0x98048000, ~0u },
    { 0x38000020, ~0u }, { 0x98048000, ~0u }, { 0x800305A4, ~0u }, { 0x90048000, ~0u }, { 0x4800015C, ~0u },
    { 0x808305A4, ~0u }, { 0x38000004, ~0u }, { 0x50042636, ~0u }, { 0x908305A4, ~0u }, { 0x38000008, ~0u },
    { 0x3C80CC01, ~0u }, { 0x98048000, ~0u }, { 0x38000020, ~0u }, { 0x98048000, ~0u }, { 0x800305A4, ~0u },
    { 0x90048000, ~0u }, { 0x4800012C, ~0u }, { 0x808305A4, ~0u }, { 0x38000005, ~0u }, { 0x50042636, ~0u },
    { 0x908305A4, ~0u }, { 0x38000008, ~0u }, { 0x3C80CC01, ~0u }, { 0x98048000, ~0u }, { 0x38000020, ~0u },
    { 0x98048000, ~0u }, { 0x800305A4, ~0u }, { 0x90048000, ~0u }, { 0x480000FC, ~0u }, { 0x808305A4, ~0u },
    { 0x38000006, ~0u }, { 0x50042636, ~0u }, { 0x908305A4, ~0u }, { 0x38000008, ~0u }, { 0x3C80CC01, ~0u },
    { 0x98048000, ~0u }, { 0x38000020, ~0u }, { 0x98048000, ~0u }, { 0x800305A4, ~0u }, { 0x90048000, ~0u },
    { 0x480000CC, ~0u }, { 0x808305A4, ~0u }, { 0x38000007, ~0u }, { 0x50042636, ~0u }, { 0x908305A4, ~0u },
    { 0x38000008, ~0u }, { 0x3C80CC01, ~0u }, { 0x98048000, ~0u }, { 0x38000020, ~0u }, { 0x98048000, ~0u },
    { 0x800305A4, ~0u }, { 0x90048000, ~0u }, { 0x4800009C, ~0u }, { 0x808305A4, ~0u }, { 0x38000009, ~0u },
    { 0x50042636, ~0u }, { 0x908305A4, ~0u }, { 0x38000008, ~0u }, { 0x3C80CC01, ~0u }, { 0x98048000, ~0u },
    { 0x38000020, ~0u }, { 0x98048000, ~0u }, { 0x800305A4, ~0u }, { 0x90048000, ~0u }, { 0x4800006C, ~0u },
    { 0x800305A4, ~0u }, { 0x38A00008, ~0u }, { 0x50A02636, ~0u }, { 0x900305A4, ~0u }, { 0x3C80CC01, ~0u },
    { 0x38000020, ~0u }, { 0x98A48000, ~0u }, { 0x98048000, ~0u }, { 0x800305A4, ~0u }, { 0x90048000, ~0u },
    { 0x48000040, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x38000002, ~0u }, { 0xB0030006, ~0u }, { 0x48000030, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0x38000003, ~0u }, { 0xB0030006, ~0u }, { 0x48000020, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x38000004, ~0u }, { 0xB0030006, ~0u }, { 0x48000010, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x38000005, ~0u },
    { 0xB0030006, ~0u }, { 0x80600000, 0xFFE00000 }, { 0x38000000, ~0u }, { 0xB0030002, ~0u }, { 0x4E800020, ~0u } };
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

// A case block's value, from the checked words (all signed 16-bit immediates, as addi gives them)
uint32_t MetricCaseValue(MetricOp op, uint32_t word)
{
    const auto simm = [](uint32_t i) { return (uint32_t)(int32_t)(int16_t)(kSetGPMetric[i][0] & 0xFFFF); };
    switch (op)
    {
    case MetricOp::Xf: return simm(word + 4);                                          // (li r0,value)
    case MetricOp::Bp: return ((kSetGPMetric[word + 2][0] & 0xFFFF) << 16) + simm(word + 4);   // (lis r3,hi; addi r0,r3,lo)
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
    m.state = f != 0;
    for (uint32_t i = 0; m.state && i < std::size(kSetGPMetric); i++)
        if ((Read32(f + 4 * i) & kSetGPMetric[i][1]) != kSetGPMetric[i][0]) m.state = 0;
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
            cases[k] = { op, MetricCaseValue(op, (target - f) / 4) };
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
// checked word for word, those masked; another shape keeps the game's own.
namespace {
const uint32_t kGetFifoPtrs[] = {
    0, 0x7C030040, 0x40820018, 0, 0x80060014, 0x54060188, 0x3C068000, 0x90030018, 0, 0x7C030040, 0x40820034, 0,
    0xA0C7003A, 0xA0E70038, 0x50C7801E, 0x3C078000, 0x90030014, 0, 0xA0C70032, 0xA0070030, 0x50C0801E, 0x9003001C,
    0x4800002C, 0x80C30014, 0x80030018, 0x7C060050, 0x9003001C, 0x80C3001C, 0x2C060000, 0x40800010, 0x80030008,
    0x7C060214, 0x9003001C, 0x80030014, 0x90040000, 0x80030018, 0x90050000, 0x4E800020 };
// (the masked words: lwz r0,CPUFifo(r13); lwz r6,__piReg(r13); lwz r0,GPFifo(r13); lwz r7,__cpReg(r13) twice)
const uint32_t kGetFifoPtrsMasked[][2] = { { 0, 0x800D0000 }, { 3, 0x80CD0000 }, { 8, 0x800D0000 }, { 11, 0x80ED0000 }, { 17, 0x80ED0000 } };
struct
{
    bool scanned = false, ok = false;
    int32_t cpuFifo = 0, gpFifo = 0;   // the small-data words holding CPUFifo and GPFifo
} s_fifoPtrs;
uint64_t s_gpFifoBehindAt = 0;   // when the last call found the GP's FIFO not drained (0: drained)

void ScanGetFifoPtrs(uint32_t f)
{
    s_fifoPtrs.scanned = true;
    for (uint32_t i = 0; i < std::size(kGetFifoPtrs); i++)
    {
        const uint32_t w = Code32(f + 4 * i);
        bool ok = w == kGetFifoPtrs[i];   // (the word itself, or for a masked one its top half)
        for (auto& m : kGetFifoPtrsMasked)
            if (m[0] == i) ok = (w & 0xFFFF0000) == m[1];
        if (!ok)
        {
            LOG_INFO("native GX: GXGetFifoPtrs stays the game's (not the SDK's at {:08x})", f + 4 * i);
            return;
        }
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
    // (Rogue Leader passes its FIFO object and the two outputs from its virtual memory: each
    // access is looked up as the game's own code would; Ea)
    if (!s_fifoPtrs.ok ||
        (!g_mmuGame && (!Direct((uint32_t)ctx.r[3]) || !Direct((uint32_t)ctx.r[4]) || !Direct((uint32_t)ctx.r[5]))))
    {
        PPC_ORIGINAL(GXGetFifoPtrs);
        return;
    }
    const uint32_t r13 = (uint32_t)ctx.r[13], fifo = (uint32_t)ctx.r[3];
    const auto get = [&](uint32_t off) { return Read32(Ea(ctx, base, fifo + off, false)); };
    const auto put = [&](uint32_t a, uint32_t v) { Write32(Ea(ctx, base, a, true), v); };
    // GXFifoObj: +0x08 size, +0x14 read pointer, +0x18 write pointer, +0x1C count
    if (fifo == Read32(r13 + s_fifoPtrs.cpuFifo))
        put(fifo + 0x18, (PI_Read32(0x14) & ~0x04000000u) + 0x80000000u);   // (the PI's write pointer, its wrap bit off)
    if (fifo == Read32(r13 + s_fifoPtrs.gpFifo))
    {
        const uint64_t now = Timebase_Now();
        if (s_gpFifoBehindAt && now - s_gpFifoBehindAt < PollTicks() && GX_GpBehind()) GX_SyncGPUFor(GameWait::GfxStatus);
        put(fifo + 0x14, (((uint32_t)CP_Read16(0x3A) << 16) | CP_Read16(0x38)) + 0x80000000u);   // (the CP's read pointer)
        const uint32_t count = ((uint32_t)CP_Read16(0x32) << 16) | CP_Read16(0x30);              // (its read/write distance)
        put(fifo + 0x1C, count);
        s_gpFifoBehindAt = count ? now : 0;
    }
    else
    {
        int32_t count = (int32_t)(get(0x18) - get(0x14));
        if (count < 0) count += (int32_t)get(0x08);
        put(fifo + 0x1C, (uint32_t)count);
    }
    put((uint32_t)ctx.r[4], get(0x14));
    put((uint32_t)ctx.r[5], get(0x18));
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
// builds are checked word for word (the same in Batman Begins, Batman: Dark Tomorrow, Call of
// Duty, Enter the Matrix, Sonic Heroes, Spider-Man 2, Rebel Strike, TTYD, TMNT 2, the Zelda
// Ocarina multi pack; and Pokemon XD's, which Call of Duty 2's all 15 programs share with __GXData
// in r13's small data instead of r2's: it calls it some 6-10 times a second, each about 20 CP
// register writes through its code); the variables are read from the code at the words
// that use them (GPFifo 12, CPUFifo 63, CPGPLinked 68), __GXData from the first helper the
// function calls (word 8) or, in XD's, from word 82.
namespace {
const uint32_t kSetGPFifo[] = {
    0x7C0802A6, 0x90010004, 0x9421FFE8, 0x93E10014, 0x93C10010, 0x7C7E1B78, 0x48000001, 0x7C7F1B78, 0x48000001, 0x38600000,
    0x38800000, 0x48000001, 0x93CD0000, 0x806D0000, 0x801E0000, 0xB0030020, 0x801E0004, 0x806D0000, 0xB0030024, 0x801E001C,
    0x806D0000, 0xB0030030, 0x801E0018, 0x806D0000, 0xB0030034, 0x801E0014, 0x806D0000, 0xB0030038, 0x801E000C, 0x806D0000,
    0xB0030028, 0x801E0010, 0x806D0000, 0xB003002C, 0x801E0000, 0x806D0000, 0x540084BE, 0xB0030022, 0x801E0004, 0x806D0000,
    0x540084BE, 0xB0030026, 0x801E001C, 0x806D0000, 0x7C008670, 0xB0030032, 0x801E0018, 0x806D0000, 0x540084BE, 0xB0030036,
    0x801E0014, 0x806D0000, 0x540084BE, 0xB003003A, 0x801E000C, 0x806D0000, 0x5400843E, 0xB003002A, 0x801E0010, 0x806D0000,
    0x5400843E, 0xB003002E, 0x48000001, 0x806D0000, 0x800D0000, 0x7C030040, 0x40820024, 0x38000001, 0x980D0000, 0x38600001,
    0x38800000, 0x48000001, 0x38600001, 0x48000001, 0x48000020, 0x38000000, 0x980D0000, 0x38600000, 0x38800000, 0x48000001,
    0x38600000, 0x48000001, 0x38600001, 0x38800001, 0x48000001, 0x48000001, 0x7FE3FB78, 0x48000001, 0x8001001C, 0x83E10014,
    0x83C10010, 0x38210018, 0x7C0803A6, 0x4E800020 };
const uint32_t kSetGPFifoXD[] = {
    0x7C0802A6, 0x90010004, 0x9421FFE8, 0x93E10014, 0x93C10010, 0x7C7E1B78, 0x48000001, 0x7C7F1B78, 0x48000001, 0x38600000,
    0x38800000, 0x48000001, 0x93CD0000, 0x806D0000, 0x801E0000, 0xB0030020, 0x801E0004, 0x806D0000, 0xB0030024, 0x801E001C,
    0x806D0000, 0xB0030030, 0x801E0018, 0x806D0000, 0xB0030034, 0x801E0014, 0x806D0000, 0xB0030038, 0x801E000C, 0x806D0000,
    0xB0030028, 0x801E0010, 0x806D0000, 0xB003002C, 0x801E0000, 0x806D0000, 0x540084BE, 0xB0030022, 0x801E0004, 0x806D0000,
    0x540084BE, 0xB0030026, 0x801E001C, 0x806D0000, 0x7C008670, 0xB0030032, 0x801E0018, 0x806D0000, 0x540084BE, 0xB0030036,
    0x801E0014, 0x806D0000, 0x540084BE, 0xB003003A, 0x801E000C, 0x806D0000, 0x5400843E, 0xB003002A, 0x801E0010, 0x806D0000,
    0x5400843E, 0xB003002E, 0x48000001, 0x806D0000, 0x800D0000, 0x7C030040, 0x40820024, 0x38000001, 0x980D0000, 0x38600001,
    0x38800000, 0x48000001, 0x38600001, 0x48000001, 0x48000020, 0x38000000, 0x980D0000, 0x38600000, 0x38800000, 0x48000001,
    0x38600000, 0x48000001, 0x80A20000, 0x38000000, 0x808D0000, 0x38600001, 0x80C50008, 0x50060FBC, 0x50062EB4, 0xB0C40002,
    0x38800001, 0x80050008, 0x80AD0000, 0xB0050002, 0x48000001, 0x48000001, 0x7FE3FB78, 0x48000001, 0x8001001C, 0x83E10014,
    0x83C10010, 0x38210018, 0x7C0803A6, 0x4E800020 };

// Whether the code at f is shape (small-data offsets from r13/r2 and bl targets masked). The
// older SDK builds differ from the later ones in two ways that don't change what the code does:
// PPCSync inlined as a sync where the later ones call it (syncAt: that word may be either), and
// the last three words (lwz r0 / addi r1 / mtlr) in either order. eitherBaseAt: a small-data
// load whose base may be r13 or r2 (the variable placed in either small-data area by the game's
// linker; the caller reads the base and offset from that word and uses them).
bool SameGxCode(uint32_t f, const uint32_t* shape, size_t n, size_t syncAt = ~size_t(0), size_t eitherBaseAt = ~size_t(0))
{
    // (the epilogue's three words, as a set)
    if (n >= 4)
    {
        uint32_t want[3] = { shape[n - 4], shape[n - 3], shape[n - 2] }, have[3];
        for (int k = 0; k < 3; k++) have[k] = Code32(f + 4 * (uint32_t)(n - 4 + k));
        std::sort(want, want + 3);
        std::sort(have, have + 3);
        if (!std::equal(want, want + 3, have)) return false;
    }
    for (size_t i = 0; i < n; i++)
    {
        if (n >= 4 && i >= n - 4 && i < n - 1) continue;
        if (i == syncAt && Code32(f + 4 * (uint32_t)i) == 0x7C0004AC) continue;   // (sync)
        const uint32_t w = Code32(f + 4 * (uint32_t)i), want = shape[i];
        const uint32_t op = want >> 26, ra = (want >> 16) & 31;
        if (i == eitherBaseAt)
        {
            // (the opcode and target register as the shape's; the base r13 or r2, any offset)
            const uint32_t wra = (w >> 16) & 31;
            if ((w & 0xFFE00000) != (want & 0xFFE00000) || (wra != 13 && wra != 2)) return false;
            continue;
        }
        const uint32_t mask = ((op >= 32 && op <= 55) || op == 14) && (ra == 13 || ra == 2) ? 0xFFFF0000
                            : op == 18 && (want & 1) ? 0xFC000003 : 0xFFFFFFFF;
        if ((w & mask) != want) return false;
    }
    return true;
}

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

// Whether the code at f is the table's, word for word ({ word, mask })
template <size_t N> bool SameWords(uint32_t f, const uint32_t (&t)[N][2])
{
    for (size_t i = 0; i < N; i++)
        if ((Code32(f + 4 * (uint32_t)i) & t[i][1]) != t[i][0]) return false;
    return true;
}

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
    s_gpf.xd = SameGxCode(f, kSetGPFifoXD, std::size(kSetGPFifoXD), ~size_t(0), 82);
    if (!s_gpf.xd && !SameGxCode(f, kSetGPFifo, std::size(kSetGPFifo), 62))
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
// in 45 s through the game's code). Checked word for word (the build in 13 games: Batman Begins,
// Call of Duty 1 and 2, Chibi-Robo, NFS Most Wanted, Pokemon XD, Sonic Heroes, Spider-Man 2, Rebel
// Strike, TTYD, Timesplitters, TMNT 2 and 3) and the older one (kSetCPUFifoOld); GPFifo at word 7,
// CPUFifo at 9, CPGPLinked at 31 (28), __GXData from the first helper it calls (word 32, 29).
namespace {
const uint32_t kSetCPUFifo[] = {
    0x7C0802A6, 0x90010004, 0x9421FFE8, 0x93E10014, 0x93C10010, 0x7C7E1B78, 0x48000001, 0x800D0000, 0x3BE30000, 0x93CD0000,
    0x7C1E0040, 0x40820070, 0x801E0000, 0x39000000, 0x806D0000, 0x38C00000, 0x540000BE, 0x9003000C, 0x38000001, 0x38600001,
    0x80FE0004, 0x38800001, 0x80AD0000, 0x54E700BE, 0x90E50010, 0x80FE0018, 0x80AD0000, 0x50E801B4, 0x38E80000, 0x50C7D14A,
    0x90E50014, 0x980D0000, 0x48000001, 0x38600001, 0x38800000, 0x48000001, 0x38600001, 0x48000001, 0x4800006C, 0x880D0000,
    0x28000000, 0x41820014, 0x38600000, 0x48000001, 0x38000000, 0x980D0000, 0x38600000, 0x38800000, 0x48000001, 0x809E0000,
    0x38A00000, 0x806D0000, 0x38000000, 0x548400BE, 0x9083000C, 0x809E0004, 0x806D0000, 0x548400BE, 0x90830010, 0x809E0018,
    0x806D0000, 0x508501B4, 0x38850000, 0x5004D14A, 0x90830014, 0x48000001, 0x7FE3FB78, 0x48000001, 0x8001001C, 0x83E10014,
    0x83C10010, 0x38210018, 0x7C0803A6, 0x4E800020 };
// The older GameCube SDK's (Star Fox Adventures, Pikmin, ...): the write pointer masked with two
// rlwinm (& 0x3FFFFFE0, bit 26 clear: the same register value for a physical address), PPCSync as
// a sync; GPFifo 7, CPUFifo 9, CPGPLinked 28, its first helper call at 29
const uint32_t kSetCPUFifoOld[] = {
    0x7C0802A6, 0x90010004, 0x9421FFE8, 0x93E10014, 0x93C10010, 0x7C7E1B78, 0x48000001, 0x800D0000, 0x3BE30000, 0x93CD0000,
    0x7C1E0040, 0x40820064, 0x80BE0000, 0x38000001, 0x808D0000, 0x38600001, 0x54A500BE, 0x90A4000C, 0x38800001, 0x80DE0004,
    0x80AD0000, 0x54C600BE, 0x90C50010, 0x80DE0018, 0x80AD0000, 0x54C600B4, 0x54C60188, 0x90C50014, 0x980D0000, 0x48000001,
    0x38600001, 0x38800000, 0x48000001, 0x38600001, 0x48000001, 0x48000060, 0x880D0000, 0x28000000, 0x41820014, 0x38600000,
    0x48000001, 0x38000000, 0x980D0000, 0x38600000, 0x38800000, 0x48000001, 0x801E0000, 0x806D0000, 0x540000BE, 0x9003000C,
    0x801E0004, 0x806D0000, 0x540000BE, 0x90030010, 0x801E0018, 0x806D0000, 0x540000B4, 0x54000188, 0x90030014, 0x7C0004AC,
    0x7FE3FB78, 0x48000001, 0x8001001C, 0x83E10014, 0x83C10010, 0x7C0803A6, 0x38210018, 0x4E800020 };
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
// object with more registers (words 19-39: kSetCPUFifoWiiCopy). Checked word for word; its
// variables read from the code: the object's address (lis/addi at words 10/12, again at 19 with
// 22 (21), 45, 91/92, 99), CPUFifoReady (13, 40), CPGPLinked (14, 47, 78, 89), __piReg (48, 54,
// 58, 100, 104, 108), __GXData from r2 (51, 83, 90), __cpReg (64, 70, 75, 87, 97), the link check
// (the bl at 42).
const uint32_t kSetCPUFifoWii[][2] = {
    { 0x9421FFE0, ~0u }, { 0x7C0802A6, ~0u }, { 0x90010024, ~0u }, { 0x39610020, ~0u }, { 0x48000001, kBlMask },
    { 0x7C7B1B78, ~0u }, { 0x48000001, kBlMask }, { 0x2C1B0000, ~0u }, { 0x7C7E1B78, ~0u }, { 0x40820028, ~0u },
    { 0x3C800000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0x38840000, 0xFFFF0000 }, { 0x980D0000, 0xFFFF0000 }, { 0x980D0000, 0xFFFF0000 },
    { 0x98040022, ~0u }, { 0x98040021, ~0u }, { 0x48000001, kBlMask }, { 0x48000180, ~0u }, { 0x3F800000, 0xFFFF0000 },
    { 0x807B0000, ~0u }, { 0x801B0004, ~0u }, { 0x3BFC0000, 0xFFFF0000 }, { 0x3BA00001, ~0u }, { 0x907F0000, ~0u },
    { 0x901F0004, ~0u }, { 0x807B0008, ~0u }, { 0x801B000C, ~0u }, { 0x907F0008, ~0u }, { 0x901F000C, ~0u },
    { 0x807B0010, ~0u }, { 0x801B0014, ~0u }, { 0x907F0010, ~0u }, { 0x901F0014, ~0u }, { 0x807B0018, ~0u },
    { 0x801B001C, ~0u }, { 0x907F0018, ~0u }, { 0x901F001C, ~0u }, { 0x801B0020, ~0u }, { 0x901F0020, ~0u },
    { 0x9BAD0000, 0xFFFF0000 }, { 0x9BBF0021, ~0u }, { 0x48000001, kBlMask }, { 0x5460063F, ~0u }, { 0x41820088, ~0u },
    { 0x809C0000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0x9BAD0000, 0xFFFF0000 }, { 0x806D0000, 0xFFFF0000 }, { 0x548400BE, ~0u },
    { 0x9BBF0022, ~0u }, { 0x80A20000, 0xFFFF0000 }, { 0x9083000C, ~0u }, { 0x809F0004, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x548400BE, ~0u }, { 0x90830010, ~0u }, { 0x809F0018, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x508000F4, ~0u },
    { 0x90030014, ~0u }, { 0x80050010, ~0u }, { 0x60000003, ~0u }, { 0x90050010, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0xB0030004, ~0u }, { 0x80050008, ~0u }, { 0x60000004, ~0u }, { 0x54000776, ~0u }, { 0x90050008, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0xB0030002, ~0u }, { 0x80050008, ~0u }, { 0x60000010, ~0u }, { 0x90050008, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0xB0030002, ~0u }, { 0x48000088, ~0u }, { 0x880D0000, 0xFFFF0000 }, { 0x38800000, ~0u },
    { 0x989F0022, ~0u }, { 0x2C000000, ~0u }, { 0x41820020, ~0u }, { 0x80620000, 0xFFFF0000 }, { 0x80030008, ~0u },
    { 0x54000734, ~0u }, { 0x90030008, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB0030002, ~0u }, { 0x988D0000, 0xFFFF0000 },
    { 0x80E20000, 0xFFFF0000 }, { 0x3C600000, 0xFFFF0000 }, { 0x38A30000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0x80870008, ~0u },
    { 0x548607B6, ~0u }, { 0x90C70008, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0xB0C40002, ~0u }, { 0x80830000, 0xFFFF0000 },
    { 0x806D0000, 0xFFFF0000 }, { 0x548400BE, ~0u }, { 0x9083000C, ~0u }, { 0x80850004, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x548400BE, ~0u }, { 0x90830010, ~0u }, { 0x80850018, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x508000F4, ~0u },
    { 0x90030014, ~0u }, { 0x48000001, kBlMask }, { 0x7FC3F378, ~0u }, { 0x48000001, kBlMask }, { 0x39610020, ~0u },
    { 0x48000001, kBlMask }, { 0x80010024, ~0u }, { 0x7C0803A6, ~0u }, { 0x38210020, ~0u }, { 0x4E800020, ~0u } };
// (the later SDK's copy, words 19-39: nine loads, then nine stores; the object's lis/addi at 19/21)
const uint32_t kSetCPUFifoWiiCopy[][2] = {
    { 0x3F800000, 0xFFFF0000 }, { 0x3BA00001, ~0u }, { 0x3BFC0000, 0xFFFF0000 }, { 0x801B0020, ~0u }, { 0x901F0020, ~0u },
    { 0x813B0000, ~0u }, { 0x811B0004, ~0u }, { 0x80FB0008, ~0u }, { 0x80DB000C, ~0u }, { 0x80BB0010, ~0u },
    { 0x809B0014, ~0u }, { 0x807B0018, ~0u }, { 0x801B001C, ~0u }, { 0x913F0000, ~0u }, { 0x911F0004, ~0u },
    { 0x90FF0008, ~0u }, { 0x90DF000C, ~0u }, { 0x90BF0010, ~0u }, { 0x909F0014, ~0u }, { 0x907F0018, ~0u },
    { 0x901F001C, ~0u } };
static_assert(std::size(kSetCPUFifoWii) == 120 && std::size(kSetCPUFifoWiiCopy) == 21);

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
    const bool later = SameWords(f + 4 * 19, kSetCPUFifoWiiCopy);
    for (uint32_t i = 0; i < std::size(kSetCPUFifoWii); i++)
    {
        if (later && i >= 19 && i <= 39) continue;   // (checked above)
        if ((Code32(f + 4 * i) & kSetCPUFifoWii[i][1]) != kSetCPUFifoWii[i][0]) return false;
    }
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
    s_cpf.old = SameGxCode(f, kSetCPUFifoOld, std::size(kSetCPUFifoOld));
    if (!s_cpf.old && !SameGxCode(f, kSetCPUFifo, std::size(kSetCPUFifo)))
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
const uint32_t kSaveFifoWii[] = {
    0x9421FFF0, 0x7C0802A6, 0x90010014, 0x48000001, 0x88CD0000, 0x2C060000, 0x41820028, 0x80AD0000, 0x3C800000, 0x38840000,
    0x80050014, 0x540500F4, 0x54001FFE, 0x3CA58000, 0x98040020, 0x90A40018, 0x880D0000, 0x2C000000, 0x41820034, 0x80ED0000,
    0x3C800000, 0x38840000, 0xA007003A, 0xA0A70038, 0x5005801E, 0x3C058000, 0x90040014, 0xA0070032, 0xA0A70030, 0x5005801E,
    0x90A4001C, 0x880D0000, 0x2C000000, 0x41820038, 0x3D000000, 0x3CC00000, 0x39080000, 0x38C60000, 0x80E80014, 0x80A8001C,
    0x80860018, 0x88060020, 0x90E60014, 0x90A6001C, 0x90880018, 0x98080020, 0x48000034, 0x2C060000, 0x4182002C, 0x3CA00000,
    0x38A50000, 0x80850014, 0x80050018, 0x7C840051, 0x9085001C, 0x40800010, 0x80050008, 0x7C040214, 0x9005001C, 0x48000001,
    0x80010014, 0x7C0803A6, 0x38210010, 0x4E800020 };
constexpr uint32_t kSaveFifoAbs[] = { 8, 9, 20, 21, 34, 35, 36, 37, 49, 50 };   // (the objects' addresses)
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
    const bool swapped = Code32(f + 4 * 14) == 0x90A40018 && Code32(f + 4 * 15) == 0x98040020;
    for (uint32_t i = 0; i < std::size(kSaveFifoWii); i++)
    {
        uint32_t w = Code32(f + 4 * i), want = kSaveFifoWii[i];
        if (swapped && (i == 14 || i == 15)) want = kSaveFifoWii[29 - i];
        bool abs = false;
        for (uint32_t k : kSaveFifoAbs) abs |= k == i;
        const uint32_t op = want >> 26, ra = (want >> 16) & 31;
        const uint32_t mask = abs ? 0xFFFF0000 : ((op >= 32 && op <= 55) || op == 14) && (ra == 13 || ra == 2) ? 0xFFFF0000
                            : op == 18 && (want & 1) ? 0xFC000003 : 0xFFFFFFFF;
        if ((w & mask) != want)
        {
            LOG_INFO("native GX: __GXSaveFifo stays the game's (not the Wii SDK's at {:08x})", f + 4 * i);
            return;
        }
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
const uint32_t kSaveGPFifo[][2] = {   // { word, mask }: 0 for any bl
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FFE8, ~0u }, { 0x93E10014, ~0u }, { 0x7C7F1B78, ~0u },
    { 0x48000001, 0xFC000003 }, { 0x808D0000, 0xFFFF0000 }, { 0xA004003A, ~0u }, { 0xA0840038, ~0u }, { 0x5004801E, ~0u },
    { 0x3C048000, ~0u }, { 0x901F0014, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0xA0040032, ~0u }, { 0xA0840030, ~0u },
    { 0x5004801E, ~0u }, { 0x909F001C, ~0u }, { 0x880D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x41820038, ~0u },
    { 0x808D0000, 0xFFFF0000 }, { 0x8084000C, ~0u }, { 0x3C048000, ~0u }, { 0x901F0000, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x80840010, ~0u }, { 0x3C048000, ~0u }, { 0x901F0004, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x80040014, ~0u },
    { 0x54040188, ~0u }, { 0x3C048000, ~0u }, { 0x901F0018, ~0u }, { 0x48000001, 0xFC000003 }, { 0x8001001C, ~0u },
    { 0x83E10014, ~0u }, { 0x38210018, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
struct
{
    bool scanned = false, ok = false;
    int32_t cpReg = 0, linked = 0, piReg = 0;   // their small-data offsets (r13)
} s_saveGp;

void ScanSaveGPFifo(uint32_t f)
{
    s_saveGp.scanned = true;
    for (uint32_t i = 0; i < std::size(kSaveGPFifo); i++)
        if ((Code32(f + 4 * i) & kSaveGPFifo[i][1]) != kSaveGPFifo[i][0])
        {
            LOG_INFO("native GX: GXSaveGPFifo stays the game's (not the GameCube SDK's at {:08x})", f + 4 * i);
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
    if (!s_saveGp.ok || (!g_mmuGame && !Direct(fifo)))
    {
        PPC_ORIGINAL(GXSaveGPFifo);
        return;
    }
    const auto put = [&](uint32_t off, uint32_t v) { Write32(Ea(ctx, base, fifo + off, true), v); };
    // GXFifoObj: +0x00 base, +0x04 end, +0x14 read pointer, +0x18 write pointer, +0x1C count
    put(0x14, (((uint32_t)CP_Read16(0x3A) << 16) | CP_Read16(0x38)) + 0x80000000u);   // (the CP's read pointer)
    put(0x1C, ((uint32_t)CP_Read16(0x32) << 16) | CP_Read16(0x30));                   // (its read/write distance)
    if (Read8((uint32_t)ctx.r[13] + s_saveGp.linked))
    {
        put(0x00, PI_Read32(0x0C) + 0x80000000u);
        put(0x04, PI_Read32(0x10) + 0x80000000u);
        put(0x18, (PI_Read32(0x14) & ~0x04000000u) + 0x80000000u);   // (the PI's write pointer, its wrap bit off)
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
const uint32_t kSaveCPUFifo[][2] = {   // { word, mask }: 0 for any bl
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FFE8, ~0u }, { 0x93E10014, ~0u }, { 0x7C7F1B78, ~0u },
    { 0x48000001, 0xFC000003 }, { 0x808D0000, 0xFFFF0000 }, { 0x8084000C, ~0u }, { 0x3C048000, ~0u }, { 0x901F0000, ~0u },
    { 0x808D0000, 0xFFFF0000 }, { 0x80840010, ~0u }, { 0x3C048000, ~0u }, { 0x901F0004, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x80040014, ~0u }, { 0x54040188, ~0u }, { 0x3C048000, ~0u }, { 0x901F0018, ~0u }, { 0x880D0000, 0xFFFF0000 },
    { 0x28000000, ~0u }, { 0x41820034, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0xA004003A, ~0u }, { 0xA0840038, ~0u },
    { 0x5004801E, ~0u }, { 0x3C048000, ~0u }, { 0x901F0014, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0xA0040032, ~0u },
    { 0xA0840030, ~0u }, { 0x5004801E, ~0u }, { 0x909F001C, ~0u }, { 0x4800002C, ~0u }, { 0x809F0014, ~0u },
    { 0x801F0018, ~0u }, { 0x7C040050, ~0u }, { 0x901F001C, ~0u }, { 0x809F001C, ~0u }, { 0x2C040000, ~0u },
    { 0x40800010, ~0u }, { 0x801F0008, ~0u }, { 0x7C040214, ~0u }, { 0x901F001C, ~0u }, { 0x48000001, 0xFC000003 },
    { 0x8001001C, ~0u }, { 0x83E10014, ~0u }, { 0x38210018, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
// The same code built with other registers (Thousand-Year Door): the CP's pointers read through
// r5 instead of r4 (words 22-32); the same small-data words
const uint32_t kSaveCPUFifoRegsB[][2] = {
    { 0x80AD0000, 0xFFFF0000 }, { 0xA085003A, ~0u }, { 0xA0A50038, ~0u }, { 0x5085801E, ~0u }, { 0x3C058000, ~0u },
    { 0x901F0014, ~0u }, { 0x80AD0000, 0xFFFF0000 }, { 0xA0850032, ~0u }, { 0xA0050030, ~0u }, { 0x5080801E, ~0u },
    { 0x901F001C, ~0u } };
// The first SDK's (Pikmin, Luigi's Mansion, Rogue Leader): the whole of GXSaveCPUFifo in one
// function, its GXFlush (bl at word 8) inside, with interrupts off around it (words 6 and 48);
// the same steps, the FIFO object in r30: __piReg at words 9, 13, 17, CPGPLinked 22, __cpReg 25
// and 31
const uint32_t kSaveCPUFifoFirst[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FFE8, ~0u }, { 0x93E10014, ~0u }, { 0x93C10010, ~0u },
    { 0x7C7E1B78, ~0u }, { 0x48000001, 0xFC000003 }, { 0x7C7F1B78, ~0u }, { 0x48000001, 0xFC000003 }, { 0x806D0000, 0xFFFF0000 },
    { 0x8063000C, ~0u }, { 0x3C038000, ~0u }, { 0x901E0000, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x80630010, ~0u },
    { 0x3C038000, ~0u }, { 0x901E0004, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x80030014, ~0u }, { 0x54030188, ~0u },
    { 0x3C038000, ~0u }, { 0x901E0018, ~0u }, { 0x880D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x41820034, ~0u },
    { 0x808D0000, 0xFFFF0000 }, { 0xA064003A, ~0u }, { 0xA0840038, ~0u }, { 0x5064801E, ~0u }, { 0x3C048000, ~0u },
    { 0x901E0014, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0xA0640032, ~0u }, { 0xA0040030, ~0u }, { 0x5060801E, ~0u },
    { 0x901E001C, ~0u }, { 0x4800002C, ~0u }, { 0x807E0014, ~0u }, { 0x801E0018, ~0u }, { 0x7C030050, ~0u },
    { 0x901E001C, ~0u }, { 0x807E001C, ~0u }, { 0x2C030000, ~0u }, { 0x40800010, ~0u }, { 0x801E0008, ~0u },
    { 0x7C030214, ~0u }, { 0x901E001C, ~0u }, { 0x7FE3FB78, ~0u }, { 0x48000001, 0xFC000003 }, { 0x8001001C, ~0u },
    { 0x83E10014, ~0u }, { 0x83C10010, ~0u }, { 0x7C0803A6, ~0u }, { 0x38210018, ~0u }, { 0x4E800020, ~0u } };
static_assert(std::size(kSaveCPUFifoFirst) == 55);
struct
{
    bool scanned = false, ok = false;
    int32_t piReg = 0, linked = 0, cpReg = 0;   // their small-data offsets (r13)
    uint32_t flush = 0;   // the first SDK's: its GXFlush, called first
} s_saveCpu;

// Whether the function at f is the SDK's code (b: the build with the other registers)
bool SaveCPUFifoIs(uint32_t f, bool b)
{
    for (uint32_t i = 0; i < std::size(kSaveCPUFifo); i++)
    {
        const uint32_t* want = (b && i >= 22 && i <= 32) ? kSaveCPUFifoRegsB[i - 22] : kSaveCPUFifo[i];
        if ((Code32(f + 4 * i) & want[1]) != want[0]) return false;
    }
    return true;
}

void ScanSaveCPUFifo(uint32_t f)
{
    s_saveCpu.scanned = true;
    // (the first SDK's later builds, Star Fox Adventures, Animal Crossing, 4x4 Evolution 2, Enter
    // the Matrix, Spider-Man 2, Rebel Strike, The Clone Wars, the Zelda multi pack: the same code
    // with its epilogue's mtlr and addi r1 (words 52 and 53) the other way round)
    const bool swapped = Code32(f + 4 * 52) == 0x38210018 && Code32(f + 4 * 53) == 0x7C0803A6;
    bool first = true;
    for (uint32_t i = 0; i < std::size(kSaveCPUFifoFirst) && first; i++)
    {
        const uint32_t want = swapped && (i == 52 || i == 53) ? kSaveCPUFifoFirst[105 - i][0] : kSaveCPUFifoFirst[i][0];
        first = (Code32(f + 4 * i) & kSaveCPUFifoFirst[i][1]) == want;
    }
    if (first)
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
    if (!SaveCPUFifoIs(f, false) && !SaveCPUFifoIs(f, true))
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
    if (!s_saveCpu.ok || (!g_mmuGame && !Direct(fifo)))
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
    }
    const auto at = [&](uint32_t off) { return Ea(ctx, base, fifo + off, true); };
    // GXFifoObj: +0x00 base, +0x04 end, +0x08 size, +0x14 read pointer, +0x18 write pointer, +0x1C count
    Write32(at(0x00), PI_Read32(0x0C) + 0x80000000u);
    Write32(at(0x04), PI_Read32(0x10) + 0x80000000u);
    Write32(at(0x18), (PI_Read32(0x14) & ~0x04000000u) + 0x80000000u);   // (the PI's write pointer, its wrap bit off)
    if (Read8((uint32_t)ctx.r[13] + s_saveCpu.linked))
    {
        Write32(at(0x14), (((uint32_t)CP_Read16(0x3A) << 16) | CP_Read16(0x38)) + 0x80000000u);   // (the CP's read pointer)
        Write32(at(0x1C), ((uint32_t)CP_Read16(0x32) << 16) | CP_Read16(0x30));                    // (its read/write distance)
    }
    else
    {
        int32_t count = (int32_t)(Read32(at(0x18)) - Read32(at(0x14)));
        if (count < 0) count += (int32_t)Read32(at(0x08));
        Write32(at(0x1C), (uint32_t)count);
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
// Three builds, checked word for word with their variables read from the code (small-data and
// __GXData field offsets differ by SDK version, so they are masked):
//   the first SDK's (Luigi's Mansion, Pikmin, Rogue Leader): a 32-byte frame, the dirty check;
//   a later GameCube SDK's (Star Fox Adventures, ...): the same with a 24-byte frame;
//   Thousand-Year Door's: the 24-byte frame, GXFlush called first, __GXData from r2.
// The Wii SDK's (Brawl, Mario Kart Wii, ...) reads no register itself (its helpers do) and stays
// the game's.
namespace {
// (from "lwz r4,__piReg(r13)" on, the same in all three: __GXData's loads masked to their base
// register and offset, its fields' offsets masked)
const uint32_t kEndDLTail[][2] = {
    { 0x808D0000, 0xFFFF0000 }, { 0x7FE3FB78, ~0u }, { 0x80040014, ~0u }, { 0x541E37FE, ~0u }, { 0x48000001, kBlMask },
    { 0x806D0000, 0xFFFF0000 }, { 0x48000001, kBlMask }, { 0x80600000, 0xFFE00000 }, { 0x88030000, 0xFFFF0000 },
    { 0x28000000, ~0u }, { 0x41820034, ~0u }, { 0x48000001, kBlMask }, { 0x80800000, 0xFFE00000 }, { 0x7C7D1B78, ~0u },
    { 0x38A00000, 0xFFFF0000 }, { 0x83840008, ~0u }, { 0x38640000, ~0u }, { 0x389F0024, ~0u }, { 0x48000001, kBlMask },
    { 0x80800000, 0xFFE00000 }, { 0x7FA3EB78, ~0u }, { 0x93840008, ~0u }, { 0x48000001, kBlMask },
    { 0x80600000, 0xFFE00000 }, { 0x38000000, ~0u }, { 0x281E0000, ~0u }, { 0x98030000, 0xFFFF0000 }, { 0x4082000C, ~0u },
    { 0x807F001C, ~0u }, { 0x48000008, ~0u }, { 0x38600000, ~0u } };
// (the two frames: the saves of r31-r28 after the stwu, and the epilogue after the tail)
const uint32_t kEndDLSaves32[] = { 0x9421FFE0, 0x93E1001C, 0x93C10018, 0x93A10014, 0x93810010 };
const uint32_t kEndDLEpi32[] = { 0x80010024, 0x83E1001C, 0x83C10018, 0x7C0803A6, 0x83A10014, 0x83810010, 0x38210020, 0x4E800020 };
const uint32_t kEndDLSaves24[] = { 0x9421FFE8, 0x93E10014, 0x93C10010, 0x93A1000C, 0x93810008 };
const uint32_t kEndDLEpi24[] = { 0x8001001C, 0x83E10014, 0x83C10010, 0x83A1000C, 0x83810008, 0x38210018, 0x7C0803A6, 0x4E800020 };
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
    const auto same = [&](uint32_t at, const uint32_t* w, size_t n) {
        for (size_t i = 0; i < n; i++)
            if (Code32(at + 4 * (uint32_t)i) != w[i]) return false;
        return true;
    };
    // prologue: mflr; lis rD,DisplayListFifo@h; stw r0,4(r1); stwu + saves; addi r31,rD,@l
    const uint32_t lis = Code32(f + 4), lo = Code32(f + 20);
    const uint32_t rd = (lis >> 21) & 31;
    const bool f32 = Code32(f + 12) == 0x9421FFE0;
    const uint32_t* saves = f32 ? kEndDLSaves32 : kEndDLSaves24;
    if (Code32(f) != 0x7C0802A6 || Code32(f + 8) != 0x90010004 || (lis & 0xFC1F0000) != 0x3C000000 || (rd != 3 && rd != 4) ||
        (lo & 0xFFFF0000) != (0x3BE00000 | rd << 16) || Code32(f + 12) != saves[0] || Code32(f + 16) != saves[1] ||
        Code32(f + 24) != saves[2] || Code32(f + 28) != saves[3] || Code32(f + 32) != saves[4])
        return fail("not the SDK's prologue");
    s_endDl.fifo = LisAddi(f + 4, f + 20);
    // the first call: GXFlush (one bl) or the dirty check (lwz r3,__GXData; lwz r0,dirty(r3); cmplwi; beq; bl)
    uint32_t t = f + 36;
    if ((Code32(t) & kBlMask) == 0x48000001)
    {
        s_endDl.flush = BranchTarget(t);
        t += 4;
    }
    else
    {
        if ((Code32(t) & 0xFFE00000) != 0x80600000 || (Code32(t + 4) & 0xFFFF0000) != 0x80030000 || Code32(t + 8) != 0x28000000 ||
            Code32(t + 12) != 0x41820008 || (Code32(t + 16) & kBlMask) != 0x48000001)
            return fail("not the SDK's dirty check");
        s_endDl.dirty = (int16_t)(Code32(t + 4) & 0xFFFF);
        s_endDl.setDirty = BranchTarget(t + 16);
        t += 20;
    }
    for (uint32_t i = 0; i < std::size(kEndDLTail); i++)
        if ((Code32(t + 4 * i) & kEndDLTail[i][1]) != kEndDLTail[i][0]) return fail("not the SDK's code");
    if (!same(t + 4 * (uint32_t)std::size(kEndDLTail), f32 ? kEndDLEpi32 : kEndDLEpi24, 8)) return fail("not the SDK's epilogue");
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
// 240 PI register writes a second through its code). One build, checked word for word (Batman
// Begins, Call of Duty 2; tools/sdk_libs.py EXACT names them). Their small-data words are read
// from the code: Redirect's CPGPLinked (word 17), __GXData (20), __cpReg (26, again at 35),
// __piReg (37, again at 47, 50, 52), CPUFifo (39), its GXFlush (the bl at word 10); Restore's
// CPUFifo (48, again at 54, 59), __piReg (50, again at 55, 60), CPGPLinked (66), __GXData (69),
// __cpReg (78, again at 87, 93). The helpers they call (OSDisableInterrupts, PPCMfwpar's wait
// for the pipe to empty, PPCSync) have nothing to do here: native code isn't interrupted, and our
// pipe never reports bytes still on their way (WPAR bit 0).
namespace {
constexpr uint32_t kBl = 0xFC000003;   // (any bl: its offset differs by game)
const uint32_t kRedirectGP[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FFE0, ~0u }, { 0x93E1001C, ~0u }, { 0x3BE00000, ~0u },
    { 0x93C10018, ~0u }, { 0x93A10014, ~0u }, { 0x3BA30000, ~0u }, { 0x48000001, kBl }, { 0x7C7E1B78, ~0u },
    { 0x48000001, kBl }, { 0x48000001, kBl }, { 0x546007FF, ~0u }, { 0x4082FFF8, ~0u }, { 0x3C600C01, ~0u },
    { 0x38638000, ~0u }, { 0x48000001, kBl }, { 0x880D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x41820048, ~0u },
    { 0x80AD0000, 0xFFFF0000 }, { 0x38800000, ~0u }, { 0x80050008, ~0u }, { 0x508026F6, ~0u }, { 0x90050008, ~0u },
    { 0x80050008, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB0030002, ~0u }, { 0x80050008, ~0u }, { 0x5080177A, ~0u },
    { 0x90050008, ~0u }, { 0x80050008, ~0u }, { 0x50801F38, ~0u }, { 0x90050008, ~0u }, { 0x80050008, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0xB0030002, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x53BF01B4, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x38BF0000, ~0u }, { 0x80840014, ~0u }, { 0x54840188, ~0u }, { 0x3C048000, ~0u }, { 0x90030018, ~0u },
    { 0x38800000, ~0u }, { 0x3C000400, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x5085D14A, ~0u }, { 0x9083000C, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0x90030010, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x90A30014, ~0u }, { 0x48000001, kBl },
    { 0x7FC3F378, ~0u }, { 0x48000001, kBl }, { 0x3C60CC01, ~0u }, { 0x80010024, ~0u }, { 0x83E1001C, ~0u },
    { 0x38638000, ~0u }, { 0x83C10018, ~0u }, { 0x83A10014, ~0u }, { 0x38210020, ~0u }, { 0x7C0803A6, ~0u },
    { 0x4E800020, ~0u } };
const uint32_t kRestoreGP[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FFE8, ~0u }, { 0x93E10014, ~0u }, { 0x3BE00000, ~0u },
    { 0x93C10010, ~0u }, { 0x48000001, kBl }, { 0x3CA0CC01, ~0u }, { 0x38800000, ~0u }, { 0x98858000, ~0u },
    { 0x38C00018, ~0u }, { 0x2006001F, ~0u }, { 0x98858000, ~0u }, { 0x2806001F, ~0u }, { 0x7C0903A6, ~0u },
    { 0x7C7E1B78, ~0u }, { 0x98858000, ~0u }, { 0x98858000, ~0u }, { 0x98858000, ~0u }, { 0x98858000, ~0u },
    { 0x98858000, ~0u }, { 0x98858000, ~0u }, { 0x98858000, ~0u }, { 0x98858000, ~0u }, { 0x98858000, ~0u },
    { 0x98858000, ~0u }, { 0x98858000, ~0u }, { 0x98858000, ~0u }, { 0x98858000, ~0u }, { 0x98858000, ~0u },
    { 0x98858000, ~0u }, { 0x98858000, ~0u }, { 0x98858000, ~0u }, { 0x98858000, ~0u }, { 0x98858000, ~0u },
    { 0x98858000, ~0u }, { 0x98858000, ~0u }, { 0x98858000, ~0u }, { 0x4080000C, ~0u }, { 0x98858000, ~0u },
    { 0x4200FFFC, ~0u }, { 0x48000001, kBl }, { 0x48000001, kBl }, { 0x546007FF, ~0u }, { 0x4082FFF8, ~0u },
    { 0x3C600C01, ~0u }, { 0x38638000, ~0u }, { 0x48000001, kBl }, { 0x808D0000, 0xFFFF0000 }, { 0x38C00000, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0x80040000, ~0u }, { 0x540000BE, ~0u }, { 0x9003000C, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x806D0000, 0xFFFF0000 }, { 0x80040004, ~0u }, { 0x540000BE, ~0u }, { 0x90030010, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x806D0000, 0xFFFF0000 }, { 0x80040018, ~0u }, { 0x501F01B4, ~0u }, { 0x381F0000, ~0u }, { 0x50C0D14A, ~0u },
    { 0x90030014, ~0u }, { 0x880D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x4182006C, ~0u }, { 0x80AD0000, 0xFFFF0000 },
    { 0x38800001, ~0u }, { 0x80050010, ~0u }, { 0x508007FE, ~0u }, { 0x90050010, ~0u }, { 0x80050010, ~0u },
    { 0x50800FBC, ~0u }, { 0x90050010, ~0u }, { 0x80050010, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB0030004, ~0u },
    { 0x80050008, ~0u }, { 0x5080177A, ~0u }, { 0x90050008, ~0u }, { 0x80050008, ~0u }, { 0x50C01F38, ~0u },
    { 0x90050008, ~0u }, { 0x80050008, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB0030002, ~0u }, { 0x80050008, ~0u },
    { 0x508026F6, ~0u }, { 0x90050008, ~0u }, { 0x80050008, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0xB0030002, ~0u },
    { 0x48000001, kBl }, { 0x7FC3F378, ~0u }, { 0x48000001, kBl }, { 0x8001001C, ~0u }, { 0x83E10014, ~0u },
    { 0x83C10010, ~0u }, { 0x38210018, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
static_assert(std::size(kRedirectGP) == 66 && std::size(kRestoreGP) == 104);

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
    s_redirect.ok = SameWords(f, kRedirectGP) && SameSda(f, { 26, 35 }) && SameSda(f, { 37, 47, 50, 52 });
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
    s_restore.ok = SameWords(f, kRestoreGP) && SameSda(f, { 48, 54, 59 }) && SameSda(f, { 50, 55, 60 }) &&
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
// checked word for word with __peReg's small-data offset masked; done natively only while that
// word holds the PE's register base (0xCC001000), as GXInit sets it. Each computes the
// register's value as the game's instructions do (the rlwinm masks below, with what bits the
// game's code would let through: the arguments aren't masked to their fields), from the
// register itself for the read-modify-write ones (0x02).
namespace {
const uint32_t kPokeAlphaMode[][2] = { { 0x80AD0000, 0xFFFF0000 }, { 0x5480063E, ~0u }, { 0x5060402E, ~0u }, { 0xB0050006, ~0u },
                                       { 0x4E800020, ~0u } };
const uint32_t kPokeAlphaRead[][2] = { { 0x546007B8, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x60000004, ~0u }, { 0xB0030008, ~0u },
                                       { 0x4E800020, ~0u } };
const uint32_t kPokeAlphaUpdate[][2] = { { 0x808D0000, 0xFFFF0000 }, { 0x54602536, ~0u }, { 0xA4640002, ~0u }, { 0x54630734, ~0u },
                                         { 0x7C600378, ~0u }, { 0xB0040000, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kPokeBlendMode[][2] = {
    { 0x80ED0000, 0xFFFF0000 }, { 0x2C030001, ~0u }, { 0x39200001, ~0u }, { 0x39470002, ~0u }, { 0xA0E70002, ~0u },
    { 0x41820010, ~0u }, { 0x2C030003, ~0u }, { 0x41820008, ~0u }, { 0x39200000, ~0u }, { 0x54E8003C, ~0u },
    { 0x20030003, ~0u }, { 0x7C070034, ~0u }, { 0x20030002, ~0u }, { 0x7D084B78, ~0u }, { 0x7C000034, ~0u },
    { 0x55080566, ~0u }, { 0x54E33028, ~0u }, { 0x7D031B78, ~0u }, { 0x546307FA, ~0u }, { 0x5400E13C, ~0u },
    { 0x7C600378, ~0u }, { 0x5403051E, ~0u }, { 0x54C06026, ~0u }, { 0x7C600378, ~0u }, { 0x54030628, ~0u },
    { 0x5480402E, ~0u }, { 0x7C600378, ~0u }, { 0x540306EE, ~0u }, { 0x54A02834, ~0u }, { 0x7C600378, ~0u },
    { 0x5400023E, ~0u }, { 0x64004100, ~0u }, { 0xB00A0000, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kPokeColorUpdate[][2] = { { 0x808D0000, 0xFFFF0000 }, { 0x54601D78, ~0u }, { 0xA4640002, ~0u }, { 0x54630776, ~0u },
                                         { 0x7C600378, ~0u }, { 0xB0040000, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kPokeDstAlpha[][2] = { { 0x80AD0000, 0xFFFF0000 }, { 0x5460442E, ~0u }, { 0x5080063E, ~0u }, { 0xB0050004, ~0u },
                                      { 0x4E800020, ~0u } };
const uint32_t kPokeDither[][2] = { { 0x808D0000, 0xFFFF0000 }, { 0x546015BA, ~0u }, { 0xA4640002, ~0u }, { 0x546307B8, ~0u },
                                    { 0x7C600378, ~0u }, { 0xB0040000, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kPokeZMode[][2] = { { 0x5460063E, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x540607F6, ~0u }, { 0x5480083C, ~0u },
                                   { 0x7CC00378, ~0u }, { 0x54040734, ~0u }, { 0x54A02536, ~0u }, { 0x7C800378, ~0u },
                                   { 0xB0030000, ~0u }, { 0x4E800020, ~0u } };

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
template <size_t N>
bool PokeNative(PPCContext& ctx, PokeFn& p, uint32_t f, const uint32_t (&t)[N][2], uint32_t regWord, const char* name)
{
    if (p.state < 0)
    {
        p.state = SameWords(f, t) ? 1 : 0;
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
// the hub (tools/sdk_libs.py EXACT), checked word for word here; another function by that name
// stays the game's.
namespace {
const uint32_t kPeekARGB[][2] = {
    { 0x546013BA, ~0u }, { 0x6400C800, ~0u }, { 0x54030512, ~0u }, { 0x54806126, ~0u }, { 0x7C600378, ~0u },
    { 0x5403028E, ~0u }, { 0x80030000, ~0u }, { 0x90050000, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kPokeARGB[][2] = {
    { 0x546013BA, ~0u }, { 0x6400C800, ~0u }, { 0x54030512, ~0u }, { 0x54806126, ~0u }, { 0x7C600378, ~0u },
    { 0x5403028E, ~0u }, { 0x90A30000, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kPeekZ[][2] = {
    { 0x546013BA, ~0u }, { 0x6400C800, ~0u }, { 0x54030512, ~0u }, { 0x54806126, ~0u }, { 0x7C600378, ~0u },
    { 0x5400028E, ~0u }, { 0x64030040, ~0u }, { 0x80030000, ~0u }, { 0x90050000, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kPokeZ[][2] = {
    { 0x546013BA, ~0u }, { 0x6400C800, ~0u }, { 0x54030512, ~0u }, { 0x54806126, ~0u }, { 0x7C600378, ~0u },
    { 0x5400028E, ~0u }, { 0x64030040, ~0u }, { 0x90A30000, ~0u }, { 0x4E800020, ~0u } };

int s_peekArgb = -1, s_pokeArgb = -1, s_peekZ = -1, s_pokeZ = -1;   // -1: not checked; 0: not the SDK's code; 1: it is

// One function's check, once: its words against the table
bool EfbFnReady(int& state, uint32_t f, const uint32_t (*table)[2], size_t n, const char* name)
{
    if (state < 0)
    {
        state = f != 0;
        for (uint32_t i = 0; state && i < n; i++)
            if ((Code32(f + 4 * i) & table[i][1]) != table[i][0]) state = 0;
        LOG_INFO("native GX: {} {}", name, state ? "natively" : "stays the game's (not the SDK's code)");
    }
    return state == 1;
}

// The address the SDK's words build from x (r3) and y (r4), bit for bit: rlwinm r0,r3,2,14,29;
// oris r0,r0,0xC800; rlwinm r3,r0,0,20,9 (x << 2, 10 bits); rlwinm r0,r4,12,4,19 (y << 12, 16
// bits); or. Returned before the last step, rlwinm 10,7 (bits 22-23 cleared), which the callers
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
    if (!EfbFnReady(s_pokeArgb, GameAddr(GA::GXPokeARGB), kPokeARGB, std::size(kPokeARGB), "GXPokeARGB"))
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
    if (!EfbFnReady(s_pokeZ, GameAddr(GA::GXPokeZ), kPokeZ, std::size(kPokeZ), "GXPokeZ"))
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

// The peeks store the value through the pointer in r5: reached as the game's stw would (a
// paging game's virtual pointer looked up; one a game that doesn't page can't reach directly
// runs the game's own code)
PPC_OVERRIDE(GXPeekARGB)
{
    const uint32_t out = (uint32_t)ctx.r[5];
    if (!EfbFnReady(s_peekArgb, GameAddr(GA::GXPeekARGB), kPeekARGB, std::size(kPeekARGB), "GXPeekARGB") ||
        (!g_mmuGame && !Direct(out)))
    {
        PPC_ORIGINAL(GXPeekARGB);
        return;
    }
    const uint32_t ea = EfbXY((uint32_t)ctx.r[3], (uint32_t)ctx.r[4]) & ~0x00C00000u;
    const uint32_t v = EfbLoad(base, ea);
    Write32(Ea(ctx, base, out, true), v);
    ctx.r[0] = v;   // (lwz r0,0(r3): the code leaves the value in r0, the address in r3)
    ctx.r[3] = ea;
}

PPC_OVERRIDE(GXPeekZ)
{
    const uint32_t out = (uint32_t)ctx.r[5];
    if (!EfbFnReady(s_peekZ, GameAddr(GA::GXPeekZ), kPeekZ, std::size(kPeekZ), "GXPeekZ") || (!g_mmuGame && !Direct(out)))
    {
        PPC_ORIGINAL(GXPeekZ);
        return;
    }
    const uint32_t ea = (EfbXY((uint32_t)ctx.r[3], (uint32_t)ctx.r[4]) & ~0x00C00000u) | 0x00400000u;
    const uint32_t v = EfbLoad(base, ea);
    Write32(Ea(ctx, base, out, true), v);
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
// word for word (small-data offsets, the messages' address and the calls masked: another
// release of the game); anything else stays the game's.
namespace {
const uint32_t kXdFifoCheck[][2] = {
    { 0x9421FFD0, ~0u }, { 0x7C0802A6, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90010034, ~0u }, { 0x93E1002C, ~0u },
    { 0x93C10028, ~0u }, { 0x3BC30000, 0xFFFF0000 }, { 0x93A10024, ~0u }, { 0x93810020, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x2C000001, ~0u }, { 0x418201D8, ~0u }, { 0x83ED0000, 0xFFFF0000 }, { 0x281F0000, ~0u }, { 0x40820008, ~0u },
    { 0x480001C8, ~0u }, { 0x3BBF0008, ~0u }, { 0x7FA3EB78, ~0u }, { 0x48000001, kBlMask }, { 0x3C60CC00, ~0u },
    { 0x80033014, ~0u }, { 0x90010008, ~0u }, { 0x80010008, ~0u }, { 0x541C37FE, ~0u }, { 0x281C0001, ~0u },
    { 0x40820014, ~0u }, { 0x48000001, kBlMask }, { 0x48000001, kBlMask }, { 0x7FA3EB78, ~0u }, { 0x48000001, kBlMask },
    { 0x281C0001, ~0u }, { 0x40820010, ~0u }, { 0xA07F00AC, ~0u }, { 0x38030001, ~0u }, { 0xB01F00AC, ~0u },
    { 0x80BF0088, ~0u }, { 0x28050000, ~0u }, { 0x4082000C, ~0u }, { 0x3B800000, ~0u }, { 0x480000B4, ~0u },
    { 0x83BF0020, ~0u }, { 0x7C1D2840, ~0u }, { 0x4180001C, ~0u }, { 0xA07F00AC, ~0u }, { 0x7F85E850, ~0u },
    { 0x801F0004, ~0u }, { 0x7C0301D6, ~0u }, { 0x7F9C0214, ~0u }, { 0x48000090, ~0u }, { 0x80DF0000, ~0u },
    { 0x809F0004, ~0u }, { 0xA01F00AC, ~0u }, { 0x7C66E850, ~0u }, { 0x7C862214, ~0u }, { 0x7F852050, ~0u },
    { 0x28000000, ~0u }, { 0x7F9C1A14, ~0u }, { 0x40820058, ~0u }, { 0x387E007C, ~0u }, { 0x4CC63182, ~0u },
    { 0x48000001, kBlMask }, { 0x809F0000, ~0u }, { 0x387E009C, ~0u }, { 0x80BF0004, ~0u }, { 0x4CC63182, ~0u },
    { 0x48000001, kBlMask }, { 0x809F0088, ~0u }, { 0x7FA5EB78, ~0u }, { 0x387E00B4, ~0u }, { 0x4CC63182, ~0u },
    { 0x48000001, kBlMask }, { 0x3C80CC00, ~0u }, { 0x387E00CC, ~0u }, { 0x80843014, ~0u }, { 0x4CC63182, ~0u },
    { 0x48000001, kBlMask }, { 0xA07F00AC, ~0u }, { 0x38030001, ~0u }, { 0xB01F00AC, ~0u }, { 0xA07F00AC, ~0u },
    { 0x801F0004, ~0u }, { 0x3863FFFF, ~0u }, { 0x7C0301D6, ~0u }, { 0x7F9C0214, ~0u }, { 0x939F00B4, ~0u },
    { 0x807F00B4, ~0u }, { 0x801F00B8, ~0u }, { 0x7C030040, ~0u }, { 0x40810008, ~0u }, { 0x907F00B8, ~0u },
    { 0x807F00B4, ~0u }, { 0x801F0004, ~0u }, { 0x7C030040, ~0u }, { 0x4180000C, ~0u }, { 0x38000001, ~0u },
    { 0xB01F00AE, ~0u }, { 0x48000001, kBlMask }, { 0x3861000C, ~0u }, { 0x48000001, kBlMask }, { 0x4800000C, ~0u },
    { 0x3861000C, ~0u }, { 0x48000001, kBlMask }, { 0x801F0054, ~0u }, { 0x28000001, ~0u }, { 0x4082000C, ~0u },
    { 0x38000000, ~0u }, { 0x48000048, ~0u }, { 0x80BF0020, ~0u }, { 0x809F001C, ~0u }, { 0x7C052040, ~0u },
    { 0x4180000C, ~0u }, { 0x7C842850, ~0u }, { 0x48000018, ~0u }, { 0x807F000C, ~0u }, { 0x801F0008, ~0u },
    { 0x7C841850, ~0u }, { 0x7C002850, ~0u }, { 0x7C840214, ~0u }, { 0x807F0014, ~0u }, { 0x7C032050, ~0u },
    { 0x7C831B38, ~0u }, { 0x5400F87E, ~0u }, { 0x7C001850, ~0u }, { 0x54000FFE, ~0u }, { 0x5400063E, ~0u },
    { 0x28000001, ~0u }, { 0x4182FF98, ~0u }, { 0x3861000C, ~0u }, { 0x48000001, kBlMask }, { 0x80010034, ~0u },
    { 0x83E1002C, ~0u }, { 0x83C10028, ~0u }, { 0x83A10024, ~0u }, { 0x83810020, ~0u }, { 0x7C0803A6, ~0u },
    { 0x38210030, ~0u }, { 0x4E800020, ~0u } };
struct
{
    bool scanned = false, ok = false;
    int32_t off = 0, record = 0;   // small data: the "off" flag and the record's pointer
    uint32_t text = 0;             // the messages (lis/addi at words 2 and 6; at +0x7C, +0x9C, +0xB4, +0xCC)
    // the functions it calls (by the bl's word): GXSaveCPUFifo (18), the other FIFO's getter (26),
    // GXSetCPUFifo (27, 29), its report printf (60...), the gather pipe sync (96), the timer's
    // start, step and end (98, 101, 128)
    uint32_t saveCpu = 0, otherFifo = 0, setCpu = 0, report = 0, pipeSync = 0, timerStart = 0, timerStep = 0, timerEnd = 0;
} s_xdFifo;

void ScanXdFifoCheck(uint32_t f)
{
    s_xdFifo.scanned = true;
    for (uint32_t i = 0; i < std::size(kXdFifoCheck); i++)
        if ((Code32(f + 4 * i) & kXdFifoCheck[i][1]) != kXdFifoCheck[i][0])
        {
            LOG_INFO("native GX: Pokemon XD's FIFO wrap check stays the game's (not its code at {:08x})", f + 4 * i);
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
} // namespace

// void XDFifoWrapCheck(void)
PPC_OVERRIDE(XDFifoWrapCheck)
{
    if (!s_xdFifo.scanned) ScanXdFifoCheck(GameAddr(GA::XDFifoWrapCheck));
    const uint32_t r13 = (uint32_t)ctx.r[13];
    if (!s_xdFifo.ok || g_mmuGame)
    {
        PPC_ORIGINAL(XDFifoWrapCheck);
        return;
    }
    // (cmpwi r0,1: the flag; cmplwi r31,0: the record)
    if (Read32(r13 + s_xdFifo.off) == 1) return;
    const uint32_t obj = Read32(r13 + s_xdFifo.record);
    if (!obj) return;
    if (!Direct(obj))   // (a record outside the BAT areas: the game's own code, before anything is done)
    {
        PPC_ORIGINAL(XDFifoWrapCheck);
        return;
    }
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
