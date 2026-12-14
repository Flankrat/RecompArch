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

struct
{
    bool scanned = false, ok = false;
    uint32_t ecb = 0;       // Ecb[3] (64 bytes each: +0x0C state, +0x20 idTime)
    uint32_t getTime = 0;   // the game's OSGetTime (the bl at word 45)
} s_probe;

uint32_t BlTarget(uint32_t at)
{
    const uint32_t bl = Read32(at);
    return at + (uint32_t)(((int32_t)(bl << 6)) >> 6 & ~3);   // (a 24-bit signed word offset)
}

// Whether the function at f is the build table describes
bool Matches(uint32_t f, const uint32_t (*table)[2])
{
    for (uint32_t i = 0; i < 93; i++)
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
    const int32_t chan = (int32_t)ctx.r[3];
    if (chan == 2)   // (channel 2 has no slot: always "there")
    {
        ctx.r[3] = 1;
        return;
    }
    const uint32_t exi = s_probe.ecb + (uint32_t)chan * 64, start = kProbeStart + (uint32_t)chan * 4;
    const uint32_t csr = (uint32_t)chan * 0x14;   // the channel's status register (EXI block offset)
    const uint32_t cpr = EXI_Read32(csr);
    // (the same stores the SDK makes: the ID time and the probe's start time forgotten)
    auto forget = [&] {
        Write32(exi + 0x20, 0);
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
            ppc_call_indirect(ctx, base, s_probe.getTime);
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
