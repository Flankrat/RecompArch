// SPDX-License-Identifier: GPL-2.0-only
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

#include <iterator>
#include <mutex>

std::unique_lock<std::mutex> GX_SyncGPUFor(GameWait why);   // gx_fifo.cpp
bool GX_GpBehind();                                          // gx_fifo.cpp: commands sent the graphics thread hasn't run

namespace {

// A call this soon after the last one is a polling loop's next turn (40 us: a loop's turn is
// well under that; a game checking once per frame or per draw is far apart)
uint64_t PollTicks() { return TB_FREQ / 25000; }

// CP status (0xCC000000): bit 0 over the high watermark, 1 under the low one, 2 read idle,
// 3 command idle, 4 a breakpoint hit
constexpr uint16_t kIdle = 0x0C;

uint64_t s_statusBusyAt = 0;   // when GXGetGPStatus last saw the GPU not idle (0: it was idle)
uint64_t s_tokenAt = 0;        // when GXReadDrawSync was last called
uint16_t s_lastToken = 0;      // ... and what it returned

} // namespace

// GXGetGPStatus also keeps the status in the library's own state (__GXData->cpStatus, which
// other GX functions read): lwz r9,__cpReg; lwz r8,__GXData (each from r13 or r2, as the
// game's compiler placed them); lhz r0,0(r9); stw r0,OFF(r8); ... Read from the game's
// function once; another shape keeps the game's own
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
    const uint32_t w0 = Read32(f), w1 = Read32(f + 4), w2 = Read32(f + 8), w3 = Read32(f + 12);
    const auto base = [](uint32_t w) { return (int)((w >> 16) & 31); };
    // (lwz r9 / lwz r8 from r13 or r2; lhz r0,0(r9); stw r0,d(r8))
    if ((w0 & 0xFFE00000) != 0x81200000 || (w1 & 0xFFE00000) != 0x81000000 || w2 != 0xA0090000 ||
        (w3 & 0xFFFF0000) != 0x90080000 || (base(w0) != 13 && base(w0) != 2) || (base(w1) != 13 && base(w1) != 2))
    {
        LOG_INFO("native GX: GXGetGPStatus stays the game's (not the SDK's at {:08x})", f);
        return;
    }
    s_shadow.dataBase = base(w1);
    s_shadow.dataPtr = (int16_t)(w1 & 0xFFFF);
    s_shadow.field = (int16_t)(w3 & 0xFFFF);
    s_shadow.ok = true;
    LOG_INFO("native GX: GXGetGPStatus natively (its status kept at r{}{:+} -> +{:x})", s_shadow.dataBase, s_shadow.dataPtr,
             s_shadow.field);
}

// void GXGetGPStatus(GXBool* overhi, GXBool* underlow, GXBool* readIdle, GXBool* cmdIdle, GXBool* brkpt)
PPC_OVERRIDE(GXGetGPStatus)
{
    if (!s_shadow.scanned) ScanGetGPStatus(GameAddr(GA::GXGetGPStatus));
    if (!s_shadow.ok)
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
        Write8((uint32_t)ctx.r[3 + i], (uint8_t)((st >> i) & 1));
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
        const uint32_t w = Read32(f + 4 * i);
        bool ok = w == kGetFifoPtrs[i];   // (the word itself, or for a masked one its top half)
        for (auto& m : kGetFifoPtrsMasked)
            if (m[0] == i) ok = (w & 0xFFFF0000) == m[1];
        if (!ok)
        {
            LOG_INFO("native GX: GXGetFifoPtrs stays the game's (not the SDK's at {:08x})", f + 4 * i);
            return;
        }
    }
    s_fifoPtrs.cpuFifo = (int16_t)(Read32(f) & 0xFFFF);
    s_fifoPtrs.gpFifo = (int16_t)(Read32(f + 4 * 8) & 0xFFFF);
    s_fifoPtrs.ok = true;
    LOG_INFO("native GX: GXGetFifoPtrs natively (CPUFifo r13{:+}, GPFifo r13{:+})", s_fifoPtrs.cpuFifo, s_fifoPtrs.gpFifo);
}
} // namespace

PPC_OVERRIDE(GXGetFifoPtrs)
{
    if (!s_fifoPtrs.scanned) ScanGetFifoPtrs(GameAddr(GA::GXGetFifoPtrs));
    if (!s_fifoPtrs.ok)
    {
        PPC_ORIGINAL(GXGetFifoPtrs);
        return;
    }
    const uint32_t r13 = (uint32_t)ctx.r[13], fifo = (uint32_t)ctx.r[3];
    // GXFifoObj: +0x08 size, +0x14 read pointer, +0x18 write pointer, +0x1C count
    if (fifo == Read32(r13 + s_fifoPtrs.cpuFifo))
        Write32(fifo + 0x18, (PI_Read32(0x14) & ~0x04000000u) + 0x80000000u);   // (the PI's write pointer, its wrap bit off)
    if (fifo == Read32(r13 + s_fifoPtrs.gpFifo))
    {
        const uint64_t now = Timebase_Now();
        if (s_gpFifoBehindAt && now - s_gpFifoBehindAt < PollTicks() && GX_GpBehind()) GX_SyncGPUFor(GameWait::GfxStatus);
        Write32(fifo + 0x14, (((uint32_t)CP_Read16(0x3A) << 16) | CP_Read16(0x38)) + 0x80000000u);   // (the CP's read pointer)
        const uint32_t count = ((uint32_t)CP_Read16(0x32) << 16) | CP_Read16(0x30);                  // (its read/write distance)
        Write32(fifo + 0x1C, count);
        s_gpFifoBehindAt = count ? now : 0;
    }
    else
    {
        int32_t count = (int32_t)(Read32(fifo + 0x18) - Read32(fifo + 0x14));
        if (count < 0) count += (int32_t)Read32(fifo + 0x08);
        Write32(fifo + 0x1C, (uint32_t)count);
    }
    Write32((uint32_t)ctx.r[4], Read32(fifo + 0x14));
    Write32((uint32_t)ctx.r[5], Read32(fifo + 0x18));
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
        const uint32_t w = Read32(a);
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
