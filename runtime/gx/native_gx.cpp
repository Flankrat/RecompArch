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
