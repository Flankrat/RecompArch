// SPDX-License-Identifier: GPL-2.0-only
// The memory card layer's EXI probe, natively (docs/fully-native.md: the memory card / EXI layer).
//
// __EXIProbe(chan) is the SDK's check that a device (a memory card) sits in an EXI slot and has
// sat there long enough to be used: it reads the channel's status register (0xCC006800 + chan *
// 0x14: bit 12 a device is in the slot, bit 11 one was put in or taken out since the last look,
// which it acknowledges), and keeps the time it first saw the device (__EXIProbeStartTime[chan],
// at 0x800030C0 in the OS globals) and the device's ID time (Ecb[chan].idTime, which the next
// EXIGetID refreshes). A device counts once it has been in for 300 ms (three 100 ms steps).
// Games call it through CARDProbe / CARDProbeEx in a loop while a save screen or the memory card
// manager is up: Super Mario Sunshine some 30,000 times a second (900,000 reads of the register
// in a 30 s boot), Star Fox Adventures 23,000, Spider-Man 2, Rebel Strike and Rogue Leader
// thousands. Each was a hardware register access through the game's code.
//
// Natively the answer and the state it keeps are the same (the register through the runtime's
// EXI handlers, the time from the game's own OSGetTime, the same integer arithmetic), so a game
// sees no difference. The SDK's two builds seen (kProbe, kProbeB) are checked word for word (Ecb's
// address and the bl targets differ per game); any other shape runs the game's.
#include "hw.h"
#include "../kernel/memory.h"
#include "../game_addrs.h"
#include "../cpu/cpu.h"
#include "../log.h"

#include <cstdlib>
#include <iterator>

namespace {

// { word, mask }: the GameCube SDK's __EXIProbe (EXIBios.c, with __EXIProbeStartTime), in its two
// builds: A (Sunshine, Star Fox Adventures, Melee, Animal Crossing, Clone Wars) and B, the same code
// scheduled differently (Spider-Man 2, Thousand-Year Door, Rebel Strike). Masked: Ecb's address
// (lis r3 / addi r0: A words 5 and 8, B 6 and 7) and the bl's (14 OSDisableInterrupts, 45
// OSGetTime, 48 and 51 __div2i, 86 OSRestoreInterrupts: the same places in both)
constexpr uint32_t kBl = 0xFC000003;
const uint32_t kProbe[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FFD8, ~0u }, { 0xBF610014, ~0u }, { 0x3B830000, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x2C1C0002, ~0u }, { 0x57843032, ~0u }, { 0x38030000, 0xFFFF0000 }, { 0x7FE02214, ~0u },
    { 0x4082000C, ~0u }, { 0x38600001, ~0u }, { 0x48000130, ~0u }, { 0x3BA00001, ~0u }, { 0x48000001, kBl },
    { 0x1CBC0014, ~0u }, { 0x801F000C, ~0u }, { 0x3C80CC00, ~0u }, { 0x38C46800, ~0u }, { 0x7CC62A14, ~0u },
    { 0x54000739, ~0u }, { 0x80E60000, ~0u }, { 0x7C7E1B78, ~0u }, { 0x408200CC, ~0u }, { 0x54E00529, ~0u },
    { 0x4182002C, ~0u }, { 0x80A60000, ~0u }, { 0x3C608000, ~0u }, { 0x38800000, ~0u }, { 0x70A507F5, ~0u },
    { 0x5780103A, ~0u }, { 0x386330C0, ~0u }, { 0x60A50800, ~0u }, { 0x90A60000, ~0u }, { 0x909F0020, ~0u },
    { 0x7C83012E, ~0u }, { 0x54E004E7, ~0u }, { 0x41820074, ~0u }, { 0x3FE08000, ~0u }, { 0x801F00F8, ~0u },
    { 0x3C601062, ~0u }, { 0x38634DD3, ~0u }, { 0x5400F0BE, ~0u }, { 0x7C030016, ~0u }, { 0x541BD1BE, ~0u },
    { 0x48000001, kBl }, { 0x38DB0000, ~0u }, { 0x38A00000, ~0u }, { 0x48000001, kBl }, { 0x38A00000, ~0u },
    { 0x38C00064, ~0u }, { 0x48000001, kBl }, { 0x5780103A, ~0u }, { 0x387F30C0, ~0u }, { 0x7C630214, ~0u },
    { 0x80030000, ~0u }, { 0x38840001, ~0u }, { 0x2C000000, ~0u }, { 0x40820008, ~0u }, { 0x90830000, ~0u },
    { 0x80030000, ~0u }, { 0x7C002050, ~0u }, { 0x2C000003, ~0u }, { 0x40800058, ~0u }, { 0x3BA00000, ~0u },
    { 0x48000050, ~0u }, { 0x38800000, ~0u }, { 0x3C608000, ~0u }, { 0x909F0020, ~0u }, { 0x5780103A, ~0u },
    { 0x386330C0, ~0u }, { 0x7C83012E, ~0u }, { 0x3BA00000, ~0u }, { 0x48000030, ~0u }, { 0x54E004E7, ~0u },
    { 0x4182000C, ~0u }, { 0x54E00529, ~0u }, { 0x41820020, ~0u }, { 0x38800000, ~0u }, { 0x3C608000, ~0u },
    { 0x909F0020, ~0u }, { 0x5780103A, ~0u }, { 0x386330C0, ~0u }, { 0x7C83012E, ~0u }, { 0x3BA00000, ~0u },
    { 0x7FC3F378, ~0u }, { 0x48000001, kBl }, { 0x7FA3EB78, ~0u }, { 0xBB610014, ~0u }, { 0x8001002C, ~0u },
    { 0x38210028, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kProbeB[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FFD8, ~0u }, { 0xBF610014, ~0u }, { 0x3B830000, ~0u },
    { 0x54643032, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x38030000, 0xFFFF0000 }, { 0x7FE02214, ~0u }, { 0x2C1C0002, ~0u },
    { 0x4082000C, ~0u }, { 0x38600001, ~0u }, { 0x48000130, ~0u }, { 0x3BA00001, ~0u }, { 0x48000001, kBl },
    { 0x3BC30000, ~0u }, { 0x1C1C0014, ~0u }, { 0x3C60CC00, ~0u }, { 0x38636800, ~0u }, { 0x7C630214, ~0u },
    { 0x80A30000, ~0u }, { 0x801F000C, ~0u }, { 0x54000739, ~0u }, { 0x408200CC, ~0u }, { 0x54A00529, ~0u },
    { 0x4182002C, ~0u }, { 0x80030000, ~0u }, { 0x700007F5, ~0u }, { 0x60000800, ~0u }, { 0x90030000, ~0u },
    { 0x38800000, ~0u }, { 0x909F0020, ~0u }, { 0x5780103A, ~0u }, { 0x3C608000, ~0u }, { 0x386330C0, ~0u },
    { 0x7C83012E, ~0u }, { 0x54A004E7, ~0u }, { 0x41820074, ~0u }, { 0x3FE08000, ~0u }, { 0x801F00F8, ~0u },
    { 0x5400F0BE, ~0u }, { 0x3C601062, ~0u }, { 0x38634DD3, ~0u }, { 0x7C030016, ~0u }, { 0x541BD1BE, ~0u },
    { 0x48000001, kBl }, { 0x38A00000, ~0u }, { 0x38DB0000, ~0u }, { 0x48000001, kBl }, { 0x38A00000, ~0u },
    { 0x38C00064, ~0u }, { 0x48000001, kBl }, { 0x38840001, ~0u }, { 0x5780103A, ~0u }, { 0x387F30C0, ~0u },
    { 0x7C630214, ~0u }, { 0x80030000, ~0u }, { 0x2C000000, ~0u }, { 0x40820008, ~0u }, { 0x90830000, ~0u },
    { 0x80030000, ~0u }, { 0x7C002050, ~0u }, { 0x2C000003, ~0u }, { 0x40800058, ~0u }, { 0x3BA00000, ~0u },
    { 0x48000050, ~0u }, { 0x38800000, ~0u }, { 0x909F0020, ~0u }, { 0x5780103A, ~0u }, { 0x3C608000, ~0u },
    { 0x386330C0, ~0u }, { 0x7C83012E, ~0u }, { 0x3BA00000, ~0u }, { 0x48000030, ~0u }, { 0x54A004E7, ~0u },
    { 0x4182000C, ~0u }, { 0x54A00529, ~0u }, { 0x41820020, ~0u }, { 0x38800000, ~0u }, { 0x909F0020, ~0u },
    { 0x5780103A, ~0u }, { 0x3C608000, ~0u }, { 0x386330C0, ~0u }, { 0x7C83012E, ~0u }, { 0x3BA00000, ~0u },
    { 0x7FC3F378, ~0u }, { 0x48000001, kBl }, { 0x7FA3EB78, ~0u }, { 0x8001002C, ~0u }, { 0xBB610014, ~0u },
    { 0x38210028, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
static_assert(std::size(kProbe) == 93 && std::size(kProbeB) == 93);

constexpr uint32_t kProbeStart = 0x800030C0;   // __EXIProbeStartTime[3] (the OS globals)

// The first SDK's EXIProbe (Pikmin, Luigi's Mansion, Rogue Leader): the same check without the
// ID time, its Ecb entries 56 bytes (masked: Ecb's lis/addi, words 5 and 7; the bl's: 14
// OSDisableInterrupts, 44 OSGetTime, 47 and 50 __div2i, 83 OSRestoreInterrupts). Rogue Leader polls
// it some 1,600 times a second
const uint32_t kProbeFirst[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FFD8, ~0u }, { 0xBF610014, ~0u }, { 0x3BA30000, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x1C9D0038, ~0u }, { 0x38030000, 0xFFFF0000 }, { 0x2C1D0002, ~0u }, { 0x7F602214, ~0u },
    { 0x4082000C, ~0u }, { 0x38600001, ~0u }, { 0x48000124, ~0u }, { 0x3BC00001, ~0u }, { 0x48000001, kBl },
    { 0x1CBD0014, ~0u }, { 0x801B000C, ~0u }, { 0x3C80CC00, ~0u }, { 0x38C46800, ~0u }, { 0x7CC62A14, ~0u },
    { 0x54000739, ~0u }, { 0x80E60000, ~0u }, { 0x7C7F1B78, ~0u }, { 0x408200C4, ~0u }, { 0x54E00529, ~0u },
    { 0x41820028, ~0u }, { 0x80A60000, ~0u }, { 0x3C608000, ~0u }, { 0x57A0103A, ~0u }, { 0x70A507F5, ~0u },
    { 0x386330C0, ~0u }, { 0x38800000, ~0u }, { 0x60A50800, ~0u }, { 0x90A60000, ~0u }, { 0x7C83012E, ~0u },
    { 0x54E004E7, ~0u }, { 0x41820074, ~0u }, { 0x3F808000, ~0u }, { 0x801C00F8, ~0u }, { 0x3C601062, ~0u },
    { 0x38634DD3, ~0u }, { 0x5400F0BE, ~0u }, { 0x7C030016, ~0u }, { 0x541BD1BE, ~0u }, { 0x48000001, kBl },
    { 0x38DB0000, ~0u }, { 0x38A00000, ~0u }, { 0x48000001, kBl }, { 0x38A00000, ~0u }, { 0x38C00064, ~0u },
    { 0x48000001, kBl }, { 0x57A0103A, ~0u }, { 0x387C30C0, ~0u }, { 0x7C630214, ~0u }, { 0x80030000, ~0u },
    { 0x38840001, ~0u }, { 0x28000000, ~0u }, { 0x40820008, ~0u }, { 0x90830000, ~0u }, { 0x80030000, ~0u },
    { 0x7C002050, ~0u }, { 0x2C000003, ~0u }, { 0x40800050, ~0u }, { 0x3BC00000, ~0u }, { 0x48000048, ~0u },
    { 0x3C608000, ~0u }, { 0x57A0103A, ~0u }, { 0x386330C0, ~0u }, { 0x38800000, ~0u }, { 0x7C83012E, ~0u },
    { 0x3BC00000, ~0u }, { 0x4800002C, ~0u }, { 0x54E004E7, ~0u }, { 0x4182000C, ~0u }, { 0x54E00529, ~0u },
    { 0x4182001C, ~0u }, { 0x3C608000, ~0u }, { 0x57A0103A, ~0u }, { 0x386330C0, ~0u }, { 0x38800000, ~0u },
    { 0x7C83012E, ~0u }, { 0x3BC00000, ~0u }, { 0x7FE3FB78, ~0u }, { 0x48000001, kBl }, { 0x7FC3F378, ~0u },
    { 0xBB610014, ~0u }, { 0x8001002C, ~0u }, { 0x38210028, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
static_assert(std::size(kProbeFirst) == 90);

struct Probe
{
    bool scanned = false, ok = false;
    uint32_t ecb = 0;       // Ecb[3] (+0x0C state, +0x20 idTime in the later SDKs)
    uint32_t stride = 64;   // (an Ecb entry's size: 56 in the first SDK)
    bool idTime = true;     // (the later SDKs forget the device's ID time with the start time)
    uint32_t getTime = 0;   // the game's OSGetTime
};
Probe s_probe, s_probeFirst;

uint32_t BlTarget(uint32_t at)
{
    const uint32_t bl = Read32(at);
    return at + (uint32_t)(((int32_t)(bl << 6)) >> 6 & ~3);   // (a 24-bit signed word offset)
}

// Whether the function at f is the build table describes
bool Matches(uint32_t f, const uint32_t (*table)[2], uint32_t n = 93)
{
    for (uint32_t i = 0; i < n; i++)
        if ((Read32(f + 4 * i) & table[i][1]) != table[i][0]) return false;
    return true;
}

void ScanProbe(uint32_t f)
{
    s_probe.scanned = true;
    if (!f) return;
    if (getenv("RECOMP_NO_NATIVE_EXI"))   // (a test aid: the game's own, to compare)
    {
        LOG_INFO("native EXI: __EXIProbe stays the game's (RECOMP_NO_NATIVE_EXI)");
        return;
    }
    uint32_t hiWord, loWord;
    if (Matches(f, kProbe))
        hiWord = 5, loWord = 8;
    else if (Matches(f, kProbeB))
        hiWord = 6, loWord = 7;
    else
    {
        LOG_INFO("native EXI: __EXIProbe stays the game's (not one of the SDK's builds at {:08x})", f);
        return;
    }
    s_probe.ecb = (Read32(f + 4 * hiWord) << 16) + (uint32_t)(int16_t)(Read32(f + 4 * loWord) & 0xFFFF);
    s_probe.getTime = BlTarget(f + 4 * 45);
    s_probe.ok = true;
    LOG_INFO("native EXI: __EXIProbe natively (Ecb at {:08x})", s_probe.ecb);
}


// The probe itself, for either build
void RunProbe(PPCContext& ctx, uint8_t* base, const Probe& pr)
{
    const int32_t chan = (int32_t)ctx.r[3];
    if (chan == 2)   // (channel 2 has no slot: always "there")
    {
        ctx.r[3] = 1;
        return;
    }
    const uint32_t exi = pr.ecb + (uint32_t)chan * pr.stride, start = kProbeStart + (uint32_t)chan * 4;
    const uint32_t csr = (uint32_t)chan * 0x14;   // the channel's status register (EXI block offset)
    const uint32_t cpr = EXI_Read32(csr);
    // (the same stores the SDK makes: the ID time and the probe's start time forgotten)
    auto forget = [&] {
        if (pr.idTime) Write32(exi + 0x20, 0);
        Write32(start, 0);
    };
    uint32_t rc = 1;
    if (!(Read32(exi + 0x0C) & 8))   // not attached (EXI_STATE_ATTACHED)
    {
        if (cpr & 0x800)   // a device was put in or taken out: acknowledged (the other interrupts kept)
        {
            EXI_Write32(csr, (EXI_Read32(csr) & 0x7F5) | 0x800);
            forget();
        }
        if (cpr & 0x1000)   // a device is in the slot: in for 300 ms yet?
        {
            // OSGetTime() through the game's own function; then ms / 100 + 1, as the SDK works it
            // out: OSTicksToMilliseconds (ticks per ms = bus clock / 4 / 1000) and two signed
            // 64-bit divisions
            const uint32_t lr = ctx.lr;
            ctx.lr = 0;
            ppc_call_indirect(ctx, base, pr.getTime);
            ctx.lr = lr;
            const int64_t now = (int64_t)(((uint64_t)(uint32_t)ctx.r[3] << 32) | (uint32_t)ctx.r[4]);
            const uint32_t perMs = (uint32_t)(((uint64_t)(Read32(0x800000F8) >> 2) * 0x10624DD3u) >> 32) >> 6;
            const int32_t t = (int32_t)(uint32_t)(perMs ? now / (int64_t)perMs / 100 : 0) + 1;
            if (Read32(start) == 0) Write32(start, (uint32_t)t);
            if (t - (int32_t)Read32(start) < 3) rc = 0;
        }
        else
        {
            forget();
            rc = 0;
        }
    }
    else if (!(cpr & 0x1000) || (cpr & 0x800))   // attached, but taken out (or out and in again)
    {
        forget();
        rc = 0;
    }
    ctx.r[3] = rc;
}


} // namespace

// BOOL __EXIProbe(s32 chan)
PPC_OVERRIDE(__EXIProbe)
{
    if (!s_probe.scanned) ScanProbe(GameAddr(GA::__EXIProbe));
    if (!s_probe.ok)
    {
        PPC_ORIGINAL(__EXIProbe);
        return;
    }
    RunProbe(ctx, base, s_probe);
}

// BOOL EXIProbe(s32 chan): the first SDK's (the later ones' EXIProbe calls __EXIProbe)
PPC_OVERRIDE(EXIProbe)
{
    Probe& pr = s_probeFirst;
    if (!pr.scanned)
    {
        pr.scanned = true;
        const uint32_t f = GameAddr(GA::EXIProbe);
        if (f && !getenv("RECOMP_NO_NATIVE_EXI") && Matches(f, kProbeFirst, 90))
        {
            pr.ecb = (Read32(f + 4 * 5) << 16) + (uint32_t)(int16_t)(Read32(f + 4 * 7) & 0xFFFF);
            pr.stride = 56;
            pr.idTime = false;
            pr.getTime = BlTarget(f + 4 * 44);
            pr.ok = true;
        }
        LOG_INFO("native EXI: EXIProbe (the first SDK's) {}", pr.ok ? "natively" : "stays the game's");
    }
    if (!pr.ok)
    {
        PPC_ORIGINAL(EXIProbe);
        return;
    }
    RunProbe(ctx, base, pr);
}

// u32 EXIClearInterrupts(s32 chan, BOOL exi, BOOL tc, BOOL ext): the channel's status register
// read, its interrupt causes asked for written back to acknowledge them (EXI 0x2, transfer
// complete 0x8, an insertion/removal 0x800), the other interrupt bits kept; the old value
// returned. One build in 25 GameCube games; the first SDK's EXIGetID calls it on every card
// probe (Rogue Leader some 600 times a second)
namespace {
const uint32_t kClearIrqs[] = { 0x1C030014, 0x3C60CC00, 0x38E36800, 0x7CE70214, 0x80070000, 0x7C030378,
                                0x700007F5, 0x2C040000, 0x41820008, 0x60000002, 0x2C050000, 0x41820008,
                                0x60000008, 0x2C060000, 0x41820008, 0x60000800, 0x90070000, 0x4E800020 };
}

PPC_OVERRIDE(EXIClearInterrupts)
{
    static int state = -1;
    if (state < 0)
    {
        const uint32_t f = GameAddr(GA::EXIClearInterrupts);
        state = f && !getenv("RECOMP_NO_NATIVE_EXI");
        for (uint32_t i = 0; state && i < std::size(kClearIrqs); i++)
            if (Read32(f + 4 * i) != kClearIrqs[i]) state = 0;
        LOG_INFO("native EXI: EXIClearInterrupts {}", state ? "natively" : "stays the game's");
    }
    if (!state)
    {
        PPC_ORIGINAL(EXIClearInterrupts);
        return;
    }
    const uint32_t csr = (uint32_t)ctx.r[3] * 0x14;
    const uint32_t old = EXI_Read32(csr);
    uint32_t v = old & 0x7F5;   // (the interrupt masks and the clock/select bits kept; causes not acked)
    if (ctx.r[4]) v |= 0x2;
    if (ctx.r[5]) v |= 0x8;
    if (ctx.r[6]) v |= 0x800;
    EXI_Write32(csr, v);
    ctx.r[3] = old;
}

// ---- The EXI transfers, natively: EXISelect, EXIImm, EXIDma, EXISync, EXIDeselect (EXIBios.c).
//
// Every memory card operation (CARDProbe's status reads, CARDRead, CARDWrite, the card's ID) and
// the real-time clock and SRAM reads go through these: select the device on its channel, start
// an immediate transfer (1-4 bytes through the data register) or a DMA, wait for it (EXISync,
// which also copies an immediate read's bytes into the caller's buffer), deselect. Games doing
// card work make thousands of these register accesses a second (Thousand-Year Door 1,700,
// Pikmin 2,400, Melee 2,000: its __CARDReadStatus polling at boot). Natively they reach the
// runtime's EXI devices directly (EXI_Read32 / EXI_Write32), with the same state kept in the
// game's own Ecb[] (+0x04 the transfer-complete callback, +0x0C state, +0x10 the immediate
// length, +0x14 its buffer, +0x18 the locked device) and the same calls to the game's OS
// (OSDisableInterrupts / OSRestoreInterrupts, __OSMaskInterrupts / __OSUnmaskInterrupts, its
// __EXIProbe), so a game sees no difference. A transfer here ends at the write that starts it
// (exi.cpp), as before. Only the GameCube SDK's three builds in native_exi_sdk.inc (2001-2005,
// 25 games), checked word for word; any other (the Wii SDK's) runs the game's.
// RECOMP_NO_NATIVE_EXI: all the game's own (a test aid).
namespace {

#include "native_exi_sdk.inc"

constexpr uint32_t kDma = 1, kImm = 2, kSelected = 4, kAttached = 8, kLocked = 0x10;   // Ecb[].state

bool MatchesN(uint32_t f, const uint32_t (*table)[2], size_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if ((Read32(f + 4 * i) & table[i][1]) != table[i][0]) return false;
    return true;
}

// A game function called from here: up to two arguments, its result (r3)
uint32_t CallGame(PPCContext& ctx, uint8_t* base, uint32_t fn, uint32_t a = 0, uint32_t b = 0)
{
    const uint32_t lr = ctx.lr;
    ctx.r[3] = a;
    ctx.r[4] = b;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, fn);
    ctx.lr = lr;
    return (uint32_t)ctx.r[3];
}

// One build of a function: its words, where Ecb's lis/addi are, Ecb's entry size; for EXISync
// also where its OSRestoreInterrupts call is and which USB adapter check it makes
enum UsbCheck : uint8_t { kUsbAll, kUsbNoConsole, kUsbFirstId };
struct Shape
{
    const uint32_t (*table)[2];
    size_t n;
    uint8_t hi, lo, stride, restore = 0;
    UsbCheck usb = kUsbAll;
};
#define SHAPE(t, ...) Shape{ t, std::size(t), __VA_ARGS__ }
const Shape kImmShapes[] = { SHAPE(kEXIImm0, 10, 11, 64), SHAPE(kEXIImm2, 5, 7, 64), SHAPE(kEXIImm3, 5, 7, 56) };
const Shape kDmaShapes[] = { SHAPE(kEXIDma0, 10, 11, 64), SHAPE(kEXIDma2, 5, 7, 64), SHAPE(kEXIDma3, 5, 7, 56) };
const Shape kSelShapes[] = { SHAPE(kEXISelect0, 8, 9, 64), SHAPE(kEXISelect2, 5, 7, 64), SHAPE(kEXISelect4, 5, 7, 56) };
const Shape kDeselShapes[] = { SHAPE(kEXIDeselect0, 9, 10, 64), SHAPE(kEXIDeselect2, 5, 8, 64), SHAPE(kEXIDeselect4, 5, 9, 56),
                               SHAPE(kEXIDeselect5, 5, 8, 64) };
const Shape kSyncShapes[] = { SHAPE(kEXISync0, 5, 6, 64, 136, kUsbAll), SHAPE(kEXISync2, 1, 4, 64, 131, kUsbNoConsole),
                              SHAPE(kEXISync3, 4, 7, 56, 119, kUsbFirstId), SHAPE(kEXISync4, 1, 4, 64, 119, kUsbFirstId) };
#undef SHAPE

// One native function's check: the game's copy is one of the SDK's builds; Ecb's address from its
// lis/addi
struct Native
{
    bool scanned = false, ok = false;
    uint32_t at = 0, ecb = 0, stride = 64;
    const Shape* shape = nullptr;
    uint32_t Bl(uint32_t word) const { return BlTarget(at + 4 * word); }
    uint32_t Exi(int32_t chan) const { return ecb + (uint32_t)chan * stride; }   // Ecb[chan]
};

template <size_t N>
bool Scan(Native& s, uint32_t f, const char* name, const Shape (&shapes)[N])
{
    s.scanned = true;
    s.at = f;
    if (!f) return false;
    if (getenv("RECOMP_NO_NATIVE_EXI"))
    {
        LOG_INFO("native EXI: {} stays the game's (RECOMP_NO_NATIVE_EXI)", name);
        return false;
    }
    for (const Shape& sh : shapes)
        if (MatchesN(f, sh.table, sh.n))
        {
            s.shape = &sh;
            s.stride = sh.stride;
            s.ecb = (Read32(f + 4 * sh.hi) << 16) + (uint32_t)(int16_t)(Read32(f + 4 * sh.lo) & 0xFFFF);
            s.ok = true;
            LOG_INFO("native EXI: {} natively (build {}, Ecb at {:08x})", name, &sh - shapes, s.ecb);
            return true;
        }
    LOG_INFO("native EXI: {} stays the game's (not an SDK build RecompArch knows, at {:08x})", name, f);
    return false;
}

Native s_imm, s_dma, s_sync, s_sel, s_desel;

// EXIClearInterrupts(chan, exi, tc, ext), natively (its code is the same in every game seen):
// the status register's interrupt bits written back as 1 to clear them, the others kept
void ClearTc(int32_t chan)
{
    const uint32_t csr = (uint32_t)chan * 0x14;
    EXI_Write32(csr, (EXI_Read32(csr) & 0x7F5) | 8);
}

// What EXIImm and EXIDma share: the channel isn't busy and its device is selected, the
// transfer-complete callback kept (and its interrupt cleared and unmasked when there is one)
bool StartTransfer(PPCContext& ctx, uint8_t* base, const Native& s, int32_t chan, uint32_t exi, uint32_t callback,
                   uint32_t enabled, uint32_t restoreFn)
{
    const uint32_t state = Read32(exi + 0x0C);
    if ((state & (kDma | kImm)) || !(state & kSelected))
    {
        CallGame(ctx, base, restoreFn, enabled);
        return false;
    }
    Write32(exi + 0x04, callback);
    if (callback)
    {
        ClearTc(chan);
        CallGame(ctx, base, s.Bl(37), 0x200000u >> (3 * chan));   // __OSUnmaskInterrupts(OS_INTERRUPTMASK_EXI_0_TC >> 3 * chan)
    }
    return true;
}

// (srw / slw: a shift of 32 or more gives 0, as for the bytes past the fourth)
inline uint32_t ByteShift(int32_t i) { return (uint32_t)((3 - i) * 8) & 63; }

} // namespace

// BOOL EXIImm(s32 chan, void* buf, s32 len, u32 type, EXICallback callback)
PPC_OVERRIDE(EXIImm)
{
    if (!s_imm.scanned) Scan(s_imm, GameAddr(GA::EXIImm), "EXIImm", kImmShapes);
    if (!s_imm.ok)
    {
        PPC_ORIGINAL(EXIImm);
        return;
    }
    const int32_t chan = (int32_t)ctx.r[3], len = (int32_t)ctx.r[5];
    const uint32_t buf = (uint32_t)ctx.r[4], type = (uint32_t)ctx.r[6], callback = (uint32_t)ctx.r[7];
    const uint32_t exi = s_imm.Exi(chan), regs = (uint32_t)chan * 0x14;
    const uint32_t restoreFn = s_imm.Bl(22), enabled = CallGame(ctx, base, s_imm.Bl(13));   // OSDisableInterrupts
    if (!StartTransfer(ctx, base, s_imm, chan, exi, callback, enabled, restoreFn))
    {
        ctx.r[3] = 0;
        return;
    }
    Write32(exi + 0x0C, Read32(exi + 0x0C) | kImm);
    if (type != 0)   // (not a read: the bytes to send, first byte highest)
    {
        uint32_t data = 0;
        for (int32_t i = 0; i < len; i++)
            if (ByteShift(i) < 32) data |= (uint32_t)Read8(buf + (uint32_t)i) << ByteShift(i);
        EXI_Write32(regs + 0x10, data);
    }
    Write32(exi + 0x14, buf);
    Write32(exi + 0x10, type != 1 ? (uint32_t)len : 0);   // (what EXISync copies back: not for a write)
    EXI_Write32(regs + 0x0C, ((uint32_t)(len - 1) << 4) | (type << 2) | 1);   // the transfer, started
    CallGame(ctx, base, restoreFn, enabled);
    ctx.r[3] = 1;
}

// BOOL EXIDma(s32 chan, void* buf, s32 len, u32 type, EXICallback callback)
PPC_OVERRIDE(EXIDma)
{
    if (!s_dma.scanned) Scan(s_dma, GameAddr(GA::EXIDma), "EXIDma", kDmaShapes);
    if (!s_dma.ok)
    {
        PPC_ORIGINAL(EXIDma);
        return;
    }
    const int32_t chan = (int32_t)ctx.r[3];
    const uint32_t buf = (uint32_t)ctx.r[4], len = (uint32_t)ctx.r[5], type = (uint32_t)ctx.r[6], callback = (uint32_t)ctx.r[7];
    const uint32_t exi = s_dma.Exi(chan), regs = (uint32_t)chan * 0x14;
    const uint32_t restoreFn = s_dma.Bl(22), enabled = CallGame(ctx, base, s_dma.Bl(13));
    if (!StartTransfer(ctx, base, s_dma, chan, exi, callback, enabled, restoreFn))
    {
        ctx.r[3] = 0;
        return;
    }
    Write32(exi + 0x0C, Read32(exi + 0x0C) | kDma);
    EXI_Write32(regs + 0x04, buf & 0x03FFFFE0);
    EXI_Write32(regs + 0x08, len);
    EXI_Write32(regs + 0x0C, (type << 2) | 3);   // a DMA, started
    CallGame(ctx, base, restoreFn, enabled);
    ctx.r[3] = 1;
}

// BOOL EXISync(s32 chan): waits for the channel's transfer, copies an immediate read's bytes to its
// buffer; TRUE unless the device is the USB adapter (the SDK's own check, kept as it is)
PPC_OVERRIDE(EXISync)
{
    if (!s_sync.scanned) Scan(s_sync, GameAddr(GA::EXISync), "EXISync", kSyncShapes);
    if (!s_sync.ok)
    {
        PPC_ORIGINAL(EXISync);
        return;
    }
    const int32_t chan = (int32_t)ctx.r[3];
    const uint32_t exi = s_sync.Exi(chan), regs = (uint32_t)chan * 0x14;
    uint32_t rc = 0;
    while (Read32(exi + 0x0C) & kSelected)
    {
        if (EXI_Read32(regs + 0x0C) & 1) continue;   // (still going: never here, a transfer ends at its start)
        const uint32_t enabled = CallGame(ctx, base, s_sync.Bl(17));   // OSDisableInterrupts
        if (Read32(exi + 0x0C) & kSelected)
        {
            // CompleteTransfer: an immediate read's bytes into its buffer, the channel no longer busy
            const uint32_t state = Read32(exi + 0x0C);
            if (state & (kDma | kImm))
            {
                const int32_t len = (int32_t)Read32(exi + 0x10);
                if ((state & kImm) && len > 0)
                {
                    const uint32_t buf = Read32(exi + 0x14), data = EXI_Read32(regs + 0x10);
                    for (int32_t i = 0; i < len; i++)
                        Write8(buf + (uint32_t)i, (uint8_t)(ByteShift(i) < 32 ? data >> ByteShift(i) : 0));
                }
                Write32(exi + 0x0C, Read32(exi + 0x0C) & ~(kDma | kImm));
            }
            // The SDK's USB adapter check: FALSE only for it (a 4-byte read of its ID at 1 MHz, on
            // a development kit's DI config). The 2003+ SDK also checks the console type and
            // knows three IDs (and the device code 0x8200); the first SDK one ID
            const UsbCheck usb = s_sync.shape->usb;
            const uint32_t diConfig = DI_Read32(0x24) & 0xFF;   // __OSGetDIConfig
            if (diConfig != 0xFF ||
                (usb == kUsbAll && (CallGame(ctx, base, s_sync.Bl(104)) & 0xF0000000) == 0x20000000) ||   // OSGetConsoleType
                Read32(exi + 0x10) != 4 || (EXI_Read32(regs) & 0x70))
                rc = 1;
            else
            {
                const uint32_t id = EXI_Read32(regs + 0x10);
                if (usb == kUsbFirstId)
                    rc = id != 0x01010000;
                else
                    rc = (id == 0x01010000 || id == 0x05070000 || id == 0x04220001) ? (Read16(0x800030E6) == 0x8200) : 1;
            }
        }
        CallGame(ctx, base, s_sync.Bl(s_sync.shape->restore), enabled);   // OSRestoreInterrupts
        break;
    }
    ctx.r[3] = rc;
}

// BOOL EXISelect(s32 chan, u32 dev, u32 freq)
PPC_OVERRIDE(EXISelect)
{
    if (!s_sel.scanned) Scan(s_sel, GameAddr(GA::EXISelect), "EXISelect", kSelShapes);
    if (!s_sel.ok)
    {
        PPC_ORIGINAL(EXISelect);
        return;
    }
    const int32_t chan = (int32_t)ctx.r[3];
    const uint32_t dev = (uint32_t)ctx.r[4], freq = (uint32_t)ctx.r[5];
    const uint32_t exi = s_sel.Exi(chan), regs = (uint32_t)chan * 0x14;
    const uint32_t restoreFn = s_sel.Bl(34), enabled = CallGame(ctx, base, s_sel.Bl(11));
    bool ok = !(Read32(exi + 0x0C) & kSelected);
    if (ok && chan != 2)
    {
        // a memory card (device 0) must be in its slot; and the channel locked to this device
        if (dev == 0 && !(Read32(exi + 0x0C) & kAttached) && !CallGame(ctx, base, s_sel.Bl(24), (uint32_t)chan))   // __EXIProbe
            ok = false;
        else if (!(Read32(exi + 0x0C) & kLocked) || Read32(exi + 0x18) != dev)
            ok = false;
    }
    if (!ok)
    {
        CallGame(ctx, base, restoreFn, enabled);
        ctx.r[3] = 0;
        return;
    }
    Write32(exi + 0x0C, Read32(exi + 0x0C) | kSelected);
    EXI_Write32(regs, (EXI_Read32(regs) & 0x405) | ((1u << dev) << 7) | (freq << 4));   // chip select and clock
    if (Read32(exi + 0x0C) & kAttached)   // (the card's own interrupt off while it is selected)
    {
        if (chan == 0) CallGame(ctx, base, s_sel.Bl(63), 0x100000);   // __OSMaskInterrupts(OS_INTERRUPTMASK_EXI_0_EXT)
        else if (chan == 1) CallGame(ctx, base, s_sel.Bl(66), 0x20000);   // (EXI_1_EXT)
    }
    CallGame(ctx, base, restoreFn, enabled);
    ctx.r[3] = 1;
}

// BOOL EXIDeselect(s32 chan)
PPC_OVERRIDE(EXIDeselect)
{
    if (!s_desel.scanned) Scan(s_desel, GameAddr(GA::EXIDeselect), "EXIDeselect", kDeselShapes);
    if (!s_desel.ok)
    {
        PPC_ORIGINAL(EXIDeselect);
        return;
    }
    const int32_t chan = (int32_t)ctx.r[3];
    const uint32_t exi = s_desel.Exi(chan), regs = (uint32_t)chan * 0x14;
    const uint32_t restoreFn = s_desel.Bl(18), enabled = CallGame(ctx, base, s_desel.Bl(12));
    if (!(Read32(exi + 0x0C) & kSelected))
    {
        CallGame(ctx, base, restoreFn, enabled);
        ctx.r[3] = 0;
        return;
    }
    Write32(exi + 0x0C, Read32(exi + 0x0C) & ~kSelected);
    const uint32_t cpr = EXI_Read32(regs);
    EXI_Write32(regs, cpr & 0x405);   // no device selected (the interrupt enables kept)
    if (Read32(exi + 0x0C) & kAttached)
    {
        if (chan == 0) CallGame(ctx, base, s_desel.Bl(41), 0x100000);   // __OSUnmaskInterrupts
        else if (chan == 1) CallGame(ctx, base, s_desel.Bl(44), 0x20000);
    }
    CallGame(ctx, base, restoreFn, enabled);
    // (a memory card that was selected: still in its slot?)
    ctx.r[3] = (chan != 2 && (cpr & 0x80)) ? (CallGame(ctx, base, s_desel.Bl(52), (uint32_t)chan) ? 1 : 0) : 1;
}

// ---- The EXI library's interrupt handlers, natively (EXIBios.c), the 2003-2005 GameCube SDK's
// build (16 games: Thousand-Year Door, Pokemon XD, Rebel Strike, ...): EXIIntrruptHandler (a
// device's EXI interrupt: acknowledged, the channel's EXI callback) and TCIntrruptHandler (a
// transfer complete: its interrupt masked, acknowledged; an immediate read's bytes copied from
// the channel's data register to its buffer, the channel no longer busy, the transfer callback).
// Each callback runs with a cleared exception context made current, as the SDK does. Checked
// word for word; Ecb[] (64 bytes: +0 EXI callback, +4 transfer callback, +12 state, +16
// immediate length, +20 its buffer) is the lis/addi at words 16/17 (TC) and 23/24 (EXI)
namespace {
const uint32_t kTcIrq[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FD08, ~0u }, { 0x93E102F4, ~0u }, { 0x93C102F0, ~0u },
    { 0x93A102EC, ~0u }, { 0x938102E8, ~0u }, { 0x3B840000, ~0u }, { 0x7C650734, ~0u }, { 0x3805FFF6, ~0u },
    { 0x3C605555, ~0u }, { 0x38635556, ~0u }, { 0x7C630096, ~0u }, { 0x54600FFE, ~0u }, { 0x7FC30214, ~0u },
    { 0x57C43032, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x38030000, 0xFFFF0000 }, { 0x7FE02214, ~0u }, { 0x3C008000, ~0u },
    { 0x7C032C30, ~0u }, { 0x48000001, kBl }, { 0x1CFE0014, ~0u }, { 0x3CC0CC00, ~0u }, { 0x38666800, ~0u },
    { 0x7C633A14, ~0u }, { 0x80030000, ~0u }, { 0x700007F5, ~0u }, { 0x60000008, ~0u }, { 0x90030000, ~0u },
    { 0x801F0004, ~0u }, { 0x7C1D0378, ~0u }, { 0x28000000, ~0u }, { 0x41820174, ~0u }, { 0x38800000, ~0u },
    { 0x909F0004, ~0u }, { 0x801F000C, ~0u }, { 0x540007BF, ~0u }, { 0x4182012C, ~0u }, { 0x801F000C, ~0u },
    { 0x540007BD, ~0u }, { 0x41820114, ~0u }, { 0x807F0010, ~0u }, { 0x2C030000, ~0u }, { 0x41820108, ~0u },
    { 0x80BF0014, ~0u }, { 0x38066800, ~0u }, { 0x7CC03A14, ~0u }, { 0x80060010, ~0u }, { 0x408100F4, ~0u },
    { 0x38E3FFF8, ~0u }, { 0x2C030008, ~0u }, { 0x408100BC, ~0u }, { 0x38C70007, ~0u }, { 0x54C6E8FE, ~0u },
    { 0x7CC903A6, ~0u }, { 0x2C070000, ~0u }, { 0x408100A8, ~0u }, { 0x20C40003, ~0u }, { 0x54C61838, ~0u },
    { 0x7C063430, ~0u }, { 0x98C50000, ~0u }, { 0x38C40001, ~0u }, { 0x20C60003, ~0u }, { 0x54C61838, ~0u },
    { 0x7C063430, ~0u }, { 0x98C50001, ~0u }, { 0x38C40002, ~0u }, { 0x20C60003, ~0u }, { 0x54C61838, ~0u },
    { 0x7C063430, ~0u }, { 0x98C50002, ~0u }, { 0x7CC400D0, ~0u }, { 0x54C61838, ~0u }, { 0x7C063430, ~0u },
    { 0x98C50003, ~0u }, { 0x38C40004, ~0u }, { 0x20C60003, ~0u }, { 0x54C61838, ~0u }, { 0x7C063430, ~0u },
    { 0x98C50004, ~0u }, { 0x38C40005, ~0u }, { 0x20C60003, ~0u }, { 0x54C61838, ~0u }, { 0x7C063430, ~0u },
    { 0x98C50005, ~0u }, { 0x38C40006, ~0u }, { 0x20C60003, ~0u }, { 0x54C61838, ~0u }, { 0x7C063430, ~0u },
    { 0x98C50006, ~0u }, { 0x38C40007, ~0u }, { 0x20C60003, ~0u }, { 0x54C61838, ~0u }, { 0x7C063430, ~0u },
    { 0x98C50007, ~0u }, { 0x38A50008, ~0u }, { 0x38840008, ~0u }, { 0x4200FF60, ~0u }, { 0x7CC41850, ~0u },
    { 0x7CC903A6, ~0u }, { 0x7C041800, ~0u }, { 0x40800020, ~0u }, { 0x20640003, ~0u }, { 0x54631838, ~0u },
    { 0x7C031C30, ~0u }, { 0x98650000, ~0u }, { 0x38A50001, ~0u }, { 0x38840001, ~0u }, { 0x4200FFE8, ~0u },
    { 0x801F000C, ~0u }, { 0x5400003A, ~0u }, { 0x901F000C, ~0u }, { 0x38610020, ~0u }, { 0x48000001, kBl },
    { 0x38610020, ~0u }, { 0x48000001, kBl }, { 0x387E0000, ~0u }, { 0x389C0000, ~0u }, { 0x399D0000, ~0u },
    { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u }, { 0x38610020, ~0u }, { 0x48000001, kBl }, { 0x7F83E378, ~0u },
    { 0x48000001, kBl }, { 0x800102FC, ~0u }, { 0x83E102F4, ~0u }, { 0x83C102F0, ~0u }, { 0x83A102EC, ~0u },
    { 0x838102E8, ~0u }, { 0x382102F8, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kExiIrq[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FD08, ~0u }, { 0x93E102F4, ~0u }, { 0x93C102F0, ~0u },
    { 0x93A102EC, ~0u }, { 0x3BE40000, ~0u }, { 0x7C630734, ~0u }, { 0x3803FFF7, ~0u }, { 0x3C605555, ~0u },
    { 0x38635556, ~0u }, { 0x7C630096, ~0u }, { 0x54600FFE, ~0u }, { 0x7FC30214, ~0u }, { 0x1C1E0014, ~0u },
    { 0x3C60CC00, ~0u }, { 0x38636800, ~0u }, { 0x7C630214, ~0u }, { 0x80030000, ~0u }, { 0x700007F5, ~0u },
    { 0x60000002, ~0u }, { 0x90030000, ~0u }, { 0x57C43032, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x38030000, 0xFFFF0000 },
    { 0x7C602214, ~0u }, { 0x80030000, ~0u }, { 0x7C1D0378, ~0u }, { 0x28000000, ~0u }, { 0x41820038, ~0u },
    { 0x38610018, ~0u }, { 0x48000001, kBl }, { 0x38610018, ~0u }, { 0x48000001, kBl }, { 0x387E0000, ~0u },
    { 0x389F0000, ~0u }, { 0x399D0000, ~0u }, { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u }, { 0x38610018, ~0u },
    { 0x48000001, kBl }, { 0x7FE3FB78, ~0u }, { 0x48000001, kBl }, { 0x800102FC, ~0u }, { 0x83E102F4, ~0u },
    { 0x83C102F0, ~0u }, { 0x83A102EC, ~0u }, { 0x382102F8, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };

uint32_t IrqCall(PPCContext& ctx, uint8_t* base, uint32_t fn, uint32_t a, uint32_t b = 0)
{
    const uint32_t lr = ctx.lr;
    ctx.r[3] = a;
    ctx.r[4] = b;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, fn);
    ctx.lr = lr;
    return (uint32_t)ctx.r[3];
}

struct IrqVars
{
    int state = -1;   // (-1: not looked at; 0: the game's own runs; 1: natively)
    uint32_t ecb = 0, mask = 0, clearCtx = 0, setCtx = 0;
};
IrqVars s_tcIrq, s_exiIrq;

bool LookAt(IrqVars& v, uint32_t f, const uint32_t (*table)[2], uint32_t n, uint32_t hi, uint32_t lo, uint32_t clearAt,
            uint32_t setAt, uint32_t maskAt)
{
    v.state = 0;
    if (!f || getenv("RECOMP_NO_NATIVE_EXI")) return false;
    for (uint32_t i = 0; i < n; i++)
        if ((Read32(f + 4 * i) & table[i][1]) != table[i][0]) return false;
    v.ecb = (Read32(f + 4 * hi) << 16) + (uint32_t)(int16_t)(Read32(f + 4 * lo) & 0xFFFF);
    v.clearCtx = BlTarget(f + 4 * clearAt);
    v.setCtx = BlTarget(f + 4 * setAt);
    v.mask = maskAt ? BlTarget(f + 4 * maskAt) : 0;
    v.state = 1;
    return true;
}

// The callback with a cleared exception context made current (at frame + at), as the SDK does
void RunCallback(PPCContext& ctx, uint8_t* base, const IrqVars& v, uint32_t cb, uint32_t chan, uint32_t context,
                 uint32_t at)
{
    const uint32_t sp = (uint32_t)ctx.r[1], frame = sp - 760;   // (the handler's frame size)
    Write32(frame, sp);
    ctx.r[1] = frame;
    IrqCall(ctx, base, v.clearCtx, frame + at);
    IrqCall(ctx, base, v.setCtx, frame + at);
    IrqCall(ctx, base, cb, chan, context);
    IrqCall(ctx, base, v.clearCtx, frame + at);
    IrqCall(ctx, base, v.setCtx, context);
    ctx.r[1] = sp;
}
} // namespace

// static void EXIIntrruptHandler(__OSInterrupt interrupt, OSContext* context)
PPC_OVERRIDE(EXIIntrruptHandler)
{
    IrqVars& v = s_exiIrq;
    if (v.state < 0)
    {
        LookAt(v, GameAddr(GA::EXIIntrruptHandler), kExiIrq, std::size(kExiIrq), 23, 24, 31, 33, 0);
        LOG_INFO("native EXI: EXIIntrruptHandler {}", v.state ? "natively" : "stays the game's");
    }
    if (!v.state)
    {
        PPC_ORIGINAL(EXIIntrruptHandler);
        return;
    }
    const uint32_t chan = (uint32_t)((int32_t)(int16_t)ctx.r[3] - 9) / 3, context = (uint32_t)ctx.r[4];
    const uint32_t csr = chan * 0x14;
    EXI_Write32(csr, (EXI_Read32(csr) & 0x7F5) | 0x2);   // (the EXI interrupt acknowledged)
    const uint32_t cb = Read32(v.ecb + chan * 64);
    if (cb) RunCallback(ctx, base, v, cb, chan, context, 24);
}

// static void TCIntrruptHandler(__OSInterrupt interrupt, OSContext* context)
PPC_OVERRIDE(TCIntrruptHandler)
{
    IrqVars& v = s_tcIrq;
    if (v.state < 0)
    {
        LookAt(v, GameAddr(GA::TCIntrruptHandler), kTcIrq, std::size(kTcIrq), 16, 17, 114, 116, 21);
        LOG_INFO("native EXI: TCIntrruptHandler {}", v.state ? "natively" : "stays the game's");
    }
    if (!v.state)
    {
        PPC_ORIGINAL(TCIntrruptHandler);
        return;
    }
    const int32_t irq = (int16_t)ctx.r[3];
    const uint32_t chan = (uint32_t)(irq - 10) / 3, context = (uint32_t)ctx.r[4];
    const uint32_t exi = v.ecb + chan * 64, csr = chan * 0x14;
    IrqCall(ctx, base, v.mask, 0x80000000u >> irq);       // __OSMaskInterrupts: this channel's TC
    EXI_Write32(csr, (EXI_Read32(csr) & 0x7F5) | 0x8);    // (the transfer complete acknowledged)
    const uint32_t cb = Read32(exi + 4);
    if (!cb) return;
    Write32(exi + 4, 0);
    const uint32_t state = Read32(exi + 12);
    if (state & 3)   // (a DMA or an immediate transfer)
    {
        const int32_t len = (int32_t)Read32(exi + 16);
        if ((state & 2) && len > 0)   // an immediate one: its bytes, high first, into its buffer
        {
            const uint32_t buf = Read32(exi + 20), data = EXI_Read32(csr + 0x10);
            for (int32_t i = 0; i < len; i++)
                Write8(buf + i, i < 4 ? (uint8_t)(data >> ((3 - i) * 8)) : 0);   // (a shift of 32+ gives 0 on the PowerPC)
        }
        Write32(exi + 12, state & ~3u);
    }
    RunCallback(ctx, base, v, cb, chan, context, 32);
}
