// SPDX-License-Identifier: GPL-2.0-or-later
// (the native layer's state about the game's code is kept per program: game_addrs.h)
#define PPC_OVERRIDE_MODE PER_PROGRAM
// The OS layer's functions that read hardware, natively (docs/fully-native.md: the OS layer).
//
// OSGetResetButtonState: whether the console's reset button counts as pressed, with the SDK's
// debounce (a press shorter than 100 us is ignored, a release keeps it "pressed" for 40 ms)
// and its game-choice timer (the boot menu's "reset after N minutes" for kiosk discs). Games
// call it every frame or more: Teenage Mutant Ninja Turtles 2's game thread calls it in a
// loop with DVDGetDriveStatus (about 33 million reads of the PI's interrupt cause register in
// a 45 s boot), Batman: Dark Tomorrow about 4 million, 4x4 Evolution 2 and Timesplitters about
// 1 million. Natively the reset switch's state comes from the PI (hw/pi.cpp: the same bit 16 of
// the interrupt cause register the game read) and the SDK's statics are kept in the game's
// own small data, so the game's code and the native one can take turns.
#include "memory.h"
#include "../hw/hw.h"
#include "../game_addrs.h"
#include "../cpu/cpu.h"
#include "../log.h"

#include <cstdlib>
#include <iterator>

namespace {

// The SDK's OSGetResetButtonState (OSResetSW.c), the same in the 21 GameCube games seen but
// for the small-data offsets (masked to their top half: lwz/stw rX,d(r13)), the bl targets,
// and word 115, the game-choice mask (0x1F in later SDKs, 0x3F in earlier ones: both taken).
// tools: fn_shapes.py groups the games by it.
const uint32_t kResetButton[] = {
    0x7C0802A6, 0x90010004, 0x9421FFE8, 0x93E10014, 0x93C10010, 0x93A1000C, 0x48000001, 0x7C7E1B78, 0x48000001, 0x3CA0CC00,
    0x80053000, 0x540003DF, 0x408200DC, 0x800D0000, 0x2C000000, 0x40820040, 0x800D0000, 0x38C00000, 0x80AD0000, 0x38E00001,
    0x7C003278, 0x7CA53278, 0x90ED0000, 0x7CA00379, 0x41820008, 0x48000008, 0x7CC73378, 0x908D0000, 0x7CFD3B78, 0x906D0000,
    0x48000148, 0x800D0000, 0x39200000, 0x80AD0000, 0x39400001, 0x7C004A78, 0x7CA54A78, 0x7CA00379, 0x40820058, 0x3CC08000,
    0x80AD0000, 0x80E600F8, 0x3CC0431C, 0x3906DE83, 0x800D0000, 0x54E6F0BE, 0x7CC83016, 0x54C68BFE, 0x1CC60064, 0x7CE52010,
    0x7C001910, 0x54C8E8FE, 0x6C058000, 0x6D268000, 0x7C074010, 0x7CA53110, 0x7CA63110, 0x7CA500D1, 0x40820008, 0x7D2A4B78,
    0x2C0A0000, 0x4182000C, 0x38000001, 0x48000008, 0x38000000, 0x7C1D0378, 0x480000B8, 0x800D0000, 0x2C000000, 0x41820034,
    0x80AD0000, 0x38000000, 0x900D0000, 0x2C050000, 0x3BA50000, 0x41820010, 0x908D0000, 0x906D0000, 0x48000088, 0x900D0000,
    0x900D0000, 0x4800007C, 0x80CD0000, 0x39000000, 0x80ED0000, 0x7CC04278, 0x7CE54278, 0x7CA00379, 0x41820050, 0x3CA08000,
    0x800500F8, 0x3CA01062, 0x38A54DD3, 0x5400F0BE, 0x7C050016, 0x5400D1BE, 0x1C000028, 0x7CE72010, 0x7CA61910, 0x6CA68000,
    0x6D058000, 0x7C003810, 0x7CA53110, 0x7CA63110, 0x7CA500D1, 0x4182000C, 0x3BA00001, 0x48000014, 0x38000000, 0x900D0000,
    0x3BA00000, 0x900D0000, 0x3CA08000, 0x93AD0000, 0x880530E3, 0x540006FF, 0x418200A0, 0x1D40003C, 0x800500F8, 0x812D0000,
    0x810D0000, 0x5406F0BE, 0x7D40FE70, 0x7CE031D6, 0x7C0A3016, 0x7CAA31D6, 0x7D292814, 0x3BE00000, 0x7CE70214, 0x7C0AF9D6,
    0x7C070214, 0x7D080114, 0x6D078000, 0x6C658000, 0x7C044810, 0x7CA53910, 0x7CA73910, 0x7CA500D1, 0x41820048, 0x7C892010,
    0x7C681910, 0x38A00000, 0x48000001, 0x38A00000, 0x38C00002, 0x48000001, 0x38000001, 0x7C840038, 0x7C60F838, 0x7C83FA78,
    0x7C00FA78, 0x7C600379, 0x4082000C, 0x3BA00001, 0x48000008, 0x3BA00000, 0x7FC3F378, 0x48000001, 0x7FA3EB78, 0x8001001C,
    0x83E10014, 0x83C10010, 0x83A1000C, 0x38210018, 0x7C0803A6, 0x4E800020 };
constexpr uint32_t kChoiceWord = 115;   // rlwinm. r0,r0,0,27,31 (& 0x1F) or 0,26,31 (& 0x3F)

// The mask a word is compared under: small-data loads and stores by their top half, bl by its
// opcode and link bit (targets differ per game)
uint32_t WordMask(uint32_t w)
{
    const uint32_t op = w >> 26, ra = (w >> 16) & 31;
    if (((op >= 32 && op <= 55) || op == 14) && (ra == 2 || ra == 13)) return 0xFFFF0000;
    if (op == 18 && (w & 1)) return 0xFC000003;
    return 0xFFFFFFFF;
}

struct
{
    bool scanned = false, ok = false;
    uint32_t getSystemTime = 0;   // the game's __OSGetSystemTime (the bl at word 8)
    uint32_t choiceMask = 0x1F;
    // the SDK's statics (small-data offsets): Down, LastState, HoldUp and HoldDown (OSTime: high
    // word, low word), __OSStartTime
    int32_t down = 0, lastState = 0, holdUpHi = 0, holdUpLo = 0, holdDownHi = 0, holdDownLo = 0, startHi = 0, startLo = 0;
} s_rb;

int32_t SdaOffset(uint32_t f, uint32_t word) { return (int16_t)(Read32(f + 4 * word) & 0xFFFF); }

void ScanResetButton(uint32_t f)
{
    s_rb.scanned = true;
    for (uint32_t i = 0; i < std::size(kResetButton); i++)
    {
        const uint32_t w = Read32(f + 4 * i);
        const bool ok = i == kChoiceWord ? (w == 0x540006FF || w == 0x540006BF) : (w & WordMask(kResetButton[i])) == kResetButton[i];
        if (!ok)
        {
            LOG_INFO("native OS: OSGetResetButtonState stays the game's (not the SDK's at {:08x})", f + 4 * i);
            return;
        }
    }
    const uint32_t bl = Read32(f + 4 * 8);
    s_rb.getSystemTime = f + 4 * 8 + (uint32_t)(((int32_t)(bl << 6)) >> 6 & ~3);   // (bl: 24-bit signed word offset)
    s_rb.choiceMask = Read32(f + 4 * kChoiceWord) == 0x540006BF ? 0x3F : 0x1F;
    // (by the word that first reads or writes each: lwz r0,Down; lwz r0/r5,HoldUp hi/lo;
    // stw r4/r3,HoldDown lo/hi; lwz r5,LastState; lwz r9/r8,__OSStartTime lo/hi)
    s_rb.down = SdaOffset(f, 13);
    s_rb.holdUpHi = SdaOffset(f, 16);
    s_rb.holdUpLo = SdaOffset(f, 18);
    s_rb.holdDownLo = SdaOffset(f, 27);
    s_rb.holdDownHi = SdaOffset(f, 29);
    s_rb.lastState = SdaOffset(f, 70);
    s_rb.startLo = SdaOffset(f, 119);
    s_rb.startHi = SdaOffset(f, 120);
    s_rb.ok = true;
    LOG_INFO("native OS: OSGetResetButtonState natively (statics r13{:+} ..., game choice & {:#x})", s_rb.down, s_rb.choiceMask);
}

} // namespace

PPC_OVERRIDE(OSGetResetButtonState)
{
    if (!s_rb.scanned) ScanResetButton(GameAddr(GA::OSGetResetButtonState));
    if (!s_rb.ok)
    {
        PPC_ORIGINAL(OSGetResetButtonState);
        return;
    }
    const uint32_t r13 = (uint32_t)ctx.r[13];
    auto get64 = [&](int32_t hi, int32_t lo) { return (int64_t)(((uint64_t)Read32(r13 + hi) << 32) | Read32(r13 + lo)); };
    auto set64 = [&](int32_t hi, int32_t lo, int64_t v) { Write32(r13 + hi, (uint32_t)((uint64_t)v >> 32)); Write32(r13 + lo, (uint32_t)v); };

    // now: the game's own __OSGetSystemTime (the time base plus the boot ROM's adjustment)
    const uint32_t lr = ctx.lr;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, s_rb.getSystemTime);
    ctx.lr = lr;
    const int64_t now = (int64_t)(((uint64_t)(uint32_t)ctx.r[3] << 32) | (uint32_t)ctx.r[4]);

    const int64_t ticksPerSec = Read32(0x800000F8) / 4;   // OS_TIMER_CLOCK: the bus clock / 4
    uint32_t state;
    if (!(PI_Read32(0x00) & 0x00010000))   // (the reset switch: bit 16 clear while it is pressed)
    {
        if (!Read32(r13 + s_rb.down))
        {
            // just pressed: "pressed" at once only within 40 ms of the last release
            Write32(r13 + s_rb.down, 1);
            state = get64(s_rb.holdUpHi, s_rb.holdUpLo) != 0;
            set64(s_rb.holdDownHi, s_rb.holdDownLo, now);
        }
        else
        {
            // held: pressed once it has been down for 100 us (OSMicrosecondsToTicks(100))
            const int64_t t100us = ticksPerSec / 125000 * 100 / 8;
            state = get64(s_rb.holdUpHi, s_rb.holdUpLo) != 0 || now - get64(s_rb.holdDownHi, s_rb.holdDownLo) > t100us;
        }
    }
    else if (Read32(r13 + s_rb.down))
    {
        // just released: what it was, and if pressed, from when it was let go
        Write32(r13 + s_rb.down, 0);
        state = Read32(r13 + s_rb.lastState);
        set64(s_rb.holdUpHi, s_rb.holdUpLo, state ? now : 0);
    }
    else
    {
        // released: still "pressed" for 40 ms after it was let go (OSMillisecondsToTicks(40))
        const int64_t holdUp = get64(s_rb.holdUpHi, s_rb.holdUpLo);
        if (holdUp && now - holdUp < ticksPerSec / 1000 * 40)
            state = 1;
        else
        {
            state = 0;
            set64(s_rb.holdUpHi, s_rb.holdUpLo, 0);
        }
    }
    Write32(r13 + s_rb.lastState, state);

    // the game choice (boot menu; kiosk discs): N minutes after boot the button reads as
    // pressed and released in turn, a second each
    if (const uint32_t choice = Read8(0x800030E3) & s_rb.choiceMask)
    {
        const int64_t fire = get64(s_rb.startHi, s_rb.startLo) + (int64_t)choice * 60 * ticksPerSec;
        if (fire < now)
            state = (((now - fire) / ticksPerSec / 2) & 1) == 0;
    }
    ctx.r[3] = state;
}

// ---- OSGetResetSwitchState (OSResetSW.c, the first GameCube SDK: Luigi's Mansion, Pikmin):
// the same debounce as OSGetResetButtonState above, without the game-choice timer, under the
// old name. Pikmin calls it about 64 times a second, each a read of the PI's interrupt cause
// register. The Wii SDK's OSGetResetSwitchState (44 words) reads no hardware and doesn't match
// the table, so it stays the game's. Checked word for word (small-data offsets and bl targets
// masked); the statics stay in the game's small data, as with the button.
namespace {

constexpr uint32_t kBlMask = 0xFC000003;
const uint32_t kResetSwitch0[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FFE8, ~0u }, { 0x93E10014, ~0u }, { 0x93C10010, ~0u },
    { 0x93A1000C, ~0u }, { 0x48000001, kBlMask }, { 0x3C80CC00, ~0u }, { 0x80043000, ~0u }, { 0x3BA30000, ~0u },
    { 0x540003DF, ~0u }, { 0x408200E4, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x40820044, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x38800000, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x38A00001, ~0u }, { 0x7C002278, ~0u },
    { 0x7C632278, ~0u }, { 0x90AD0000, 0xFFFF0000 }, { 0x7C600379, ~0u }, { 0x41820008, ~0u }, { 0x48000008, ~0u },
    { 0x7C852378, ~0u }, { 0x7CBE2B78, ~0u }, { 0x48000001, kBlMask }, { 0x908D0000, 0xFFFF0000 }, { 0x906D0000, 0xFFFF0000 },
    { 0x48000150, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x3BE00000, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x3BC00001, ~0u },
    { 0x7C00FA78, ~0u }, { 0x7C63FA78, ~0u }, { 0x7C600379, ~0u }, { 0x4082005C, ~0u }, { 0x48000001, kBlMask },
    { 0x3CA08000, ~0u }, { 0x80ED0000, 0xFFFF0000 }, { 0x800500F8, ~0u }, { 0x3CA0431C, ~0u }, { 0x38A5DE83, ~0u },
    { 0x80CD0000, 0xFFFF0000 }, { 0x5400F0BE, ~0u }, { 0x7C050016, ~0u }, { 0x54008BFE, ~0u }, { 0x1C000064, ~0u },
    { 0x7CA72010, ~0u }, { 0x7C661910, ~0u }, { 0x5400E8FE, ~0u }, { 0x6FE48000, ~0u }, { 0x6C638000, ~0u },
    { 0x7C050010, ~0u }, { 0x7C632110, ~0u }, { 0x7C642110, ~0u }, { 0x7C6300D1, ~0u }, { 0x40820008, ~0u },
    { 0x7FFEFB78, ~0u }, { 0x2C1E0000, ~0u }, { 0x4182000C, ~0u }, { 0x38000001, ~0u }, { 0x48000008, ~0u },
    { 0x38000000, ~0u }, { 0x7C1E0378, ~0u }, { 0x480000BC, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u },
    { 0x4182002C, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x2C030000, ~0u },
    { 0x3BC30000, ~0u }, { 0x41820098, ~0u }, { 0x48000001, kBlMask }, { 0x908D0000, 0xFFFF0000 }, { 0x906D0000, 0xFFFF0000 },
    { 0x48000088, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x3BC00000, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x7C00F278, ~0u },
    { 0x7C63F278, ~0u }, { 0x7C600379, ~0u }, { 0x4182005C, ~0u }, { 0x48000001, kBlMask }, { 0x3CA08000, ~0u },
    { 0x80ED0000, 0xFFFF0000 }, { 0x800500F8, ~0u }, { 0x3CA01062, ~0u }, { 0x38A54DD3, ~0u }, { 0x80CD0000, 0xFFFF0000 },
    { 0x5400F0BE, ~0u }, { 0x7C050016, ~0u }, { 0x5400D1BE, ~0u }, { 0x1C000028, ~0u }, { 0x7CA72010, ~0u },
    { 0x7C661910, ~0u }, { 0x6C648000, ~0u }, { 0x6FC38000, ~0u }, { 0x7C002810, ~0u }, { 0x7C632110, ~0u },
    { 0x7C642110, ~0u }, { 0x7C6300D1, ~0u }, { 0x4182000C, ~0u }, { 0x3BC00001, ~0u }, { 0x48000014, ~0u },
    { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x3BC00000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x93CD0000, 0xFFFF0000 },
    { 0x7FA3EB78, ~0u }, { 0x48000001, kBlMask }, { 0x8001001C, ~0u }, { 0x7FC3F378, ~0u }, { 0x83E10014, ~0u },
    { 0x83C10010, ~0u }, { 0x7C0803A6, ~0u }, { 0x83A1000C, ~0u }, { 0x38210018, ~0u }, { 0x4E800020, ~0u } };

struct
{
    bool scanned = false, ok = false;
    uint32_t getTime = 0;   // the game's OSGetTime (the bl at word 27)
    // Down, LastState, HoldUp and HoldDown (high word, low word): small-data offsets
    int32_t down = 0, lastState = 0, holdUpHi = 0, holdUpLo = 0, holdDownHi = 0, holdDownLo = 0;
} s_rs;

void ScanResetSwitch(uint32_t f)
{
    s_rs.scanned = true;
    for (uint32_t i = 0; i < std::size(kResetSwitch0); i++)
        if ((Read32(f + 4 * i) & kResetSwitch0[i][1]) != kResetSwitch0[i][0])
        {
            LOG_INFO("native OS: OSGetResetSwitchState stays the game's (not the first SDK's at {:08x})", f + 4 * i);
            return;
        }
    const uint32_t bl = Read32(f + 4 * 27);
    s_rs.getTime = f + 4 * 27 + (uint32_t)(((int32_t)(bl << 6)) >> 6 & ~3);   // (bl: 24-bit signed word offset)
    // (by the word that first reads or writes each: lwz r0,Down; lwz r0/r3,HoldUp hi/lo;
    // stw r4/r3,HoldDown lo/hi; lwz r3,LastState)
    s_rs.down = SdaOffset(f, 12);
    s_rs.holdUpHi = SdaOffset(f, 15);
    s_rs.holdUpLo = SdaOffset(f, 17);
    s_rs.holdDownLo = SdaOffset(f, 28);
    s_rs.holdDownHi = SdaOffset(f, 29);
    s_rs.lastState = SdaOffset(f, 71);
    s_rs.ok = true;
    LOG_INFO("native OS: OSGetResetSwitchState natively (first SDK, statics r13{:+} ...)", s_rs.down);
}

} // namespace

PPC_OVERRIDE(OSGetResetSwitchState)
{
    if (!s_rs.scanned) ScanResetSwitch(GameAddr(GA::OSGetResetSwitchState));
    if (!s_rs.ok)
    {
        PPC_ORIGINAL(OSGetResetSwitchState);
        return;
    }
    const uint32_t r13 = (uint32_t)ctx.r[13];
    auto get64 = [&](int32_t hi, int32_t lo) { return (int64_t)(((uint64_t)Read32(r13 + hi) << 32) | Read32(r13 + lo)); };
    auto set64 = [&](int32_t hi, int32_t lo, int64_t v) { Write32(r13 + hi, (uint32_t)((uint64_t)v >> 32)); Write32(r13 + lo, (uint32_t)v); };
    // now: the game's own OSGetTime (the SDK calls it only on some paths; calling it every
    // time is the same, it only reads the time base)
    const uint32_t lr = ctx.lr;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, s_rs.getTime);
    ctx.lr = lr;
    const int64_t now = (int64_t)(((uint64_t)(uint32_t)ctx.r[3] << 32) | (uint32_t)ctx.r[4]);

    const int64_t ticksPerSec = Read32(0x800000F8) / 4;   // OS_TIMER_CLOCK: the bus clock / 4
    uint32_t state;
    if (!(PI_Read32(0x00) & 0x00010000))   // (the reset switch: bit 16 clear while it is pressed)
    {
        if (!Read32(r13 + s_rs.down))
        {
            // just pressed: "pressed" at once only within 40 ms of the last release
            Write32(r13 + s_rs.down, 1);
            state = get64(s_rs.holdUpHi, s_rs.holdUpLo) != 0;
            set64(s_rs.holdDownHi, s_rs.holdDownLo, now);
        }
        else
        {
            // held: pressed once it has been down for 100 us (OSMicrosecondsToTicks(100))
            const int64_t t100us = ticksPerSec / 125000 * 100 / 8;
            state = get64(s_rs.holdUpHi, s_rs.holdUpLo) != 0 || now - get64(s_rs.holdDownHi, s_rs.holdDownLo) > t100us;
        }
    }
    else if (Read32(r13 + s_rs.down))
    {
        // just released: what it was, and if pressed, from when it was let go (unlike the
        // later OSGetResetButtonState, this build leaves HoldUp alone when it wasn't)
        Write32(r13 + s_rs.down, 0);
        state = Read32(r13 + s_rs.lastState);
        if (state) set64(s_rs.holdUpHi, s_rs.holdUpLo, now);
    }
    else
    {
        // released: still "pressed" for 40 ms after it was let go (OSMillisecondsToTicks(40))
        const int64_t holdUp = get64(s_rs.holdUpHi, s_rs.holdUpLo);
        if (holdUp && now - holdUp < ticksPerSec / 1000 * 40)
            state = 1;
        else
        {
            state = 0;
            set64(s_rs.holdUpHi, s_rs.holdUpLo, 0);
        }
    }
    Write32(r13 + s_rs.lastState, state);
    ctx.r[3] = state;
}

// ---- OSGetResetCode (OSReset.c): how the game was started: the code of a reset it made itself
// (kept in the boot parameters), else the PI reset register's code bits (0xCC003024, >> 3).
// Games poll it: Thousand-Year Door some 2,000-3,000 times in a 45 s boot. Natively the same is
// read from the runtime's PI directly. Three builds, each checked word for word (only the boot
// parameters' address masked):
//   0 (2001-2002 GameCube SDKs, 13 games): a reset flag byte at 0x800030E2; set: 0x80000000
//   1 (the Wii SDK, 13 games): a {valid, code} pair in the OS's data; valid: code | 0x80000000;
//     else the register's value >> 3
//   2 (2003-2005 GameCube SDKs, 9 games): the pair as in 1, and the register's low 3 bits
//     cleared before the shift (the same result)
namespace {

struct Build
{
    const uint32_t (*words)[2];
    uint32_t n;
    int kind;            // 0: the flag byte; 1/2: the {valid, code} pair
    uint32_t hi, lo;     // the words holding the pair's address halves: lis, then addi or lwz (kind 1, 2)
};

const uint32_t kReset0[][2] = {
    { 0x3C608000, ~0u }, { 0x880330E2, ~0u }, { 0x28000000, ~0u }, { 0x4182000C, ~0u }, { 0x3C608000, ~0u },
    { 0x48000018, ~0u }, { 0x3C60CC00, ~0u }, { 0x38633000, ~0u }, { 0x80030024, ~0u }, { 0x54000038, ~0u },
    { 0x5403E8FE, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kReset1[][2] = {
    { 0x3C600000, 0xFFFF0000 }, { 0x80030000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x41820014, ~0u },
    { 0x38630000, 0xFFFF0000 }, { 0x80030004, ~0u }, { 0x64038000, ~0u }, { 0x4E800020, ~0u },
    { 0x3C60CC00, ~0u }, { 0x80033024, ~0u }, { 0x5403E8FE, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kReset2[][2] = {
    { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 }, { 0x80030000, ~0u }, { 0x2C000000, ~0u },
    { 0x41820010, ~0u }, { 0x80030004, ~0u }, { 0x64038000, ~0u }, { 0x48000018, ~0u }, { 0x3C60CC00, ~0u },
    { 0x38633000, ~0u }, { 0x80030024, ~0u }, { 0x54000038, ~0u }, { 0x5403E8FE, ~0u }, { 0x4E800020, ~0u } };

const Build kBuilds[] = {
    { kReset0, (uint32_t)std::size(kReset0), 0, 0, 0 },
    { kReset1, (uint32_t)std::size(kReset1), 1, 0, 1 },   // (lis at 0, its low half in the lwz at 1)
    { kReset2, (uint32_t)std::size(kReset2), 2, 0, 1 },
};

bool Matches(uint32_t f, const Build& b)
{
    for (uint32_t i = 0; i < b.n; i++)
        if ((Read32(f + 4 * i) & b.words[i][1]) != b.words[i][0]) return false;
    return true;
}

struct
{
    int build = -2;      // (-2: not looked at yet; -1: none, the game's own runs)
    uint32_t params = 0; // the boot parameters' {valid, code} (builds 1 and 2)
} s_reset;

} // namespace

// u32 OSGetResetCode(void)
PPC_OVERRIDE(OSGetResetCode)
{
    if (s_reset.build == -2)
    {
        s_reset.build = -1;
        const uint32_t f = GameAddr(GA::OSGetResetCode);
        for (int i = 0; f && !getenv("RECOMP_NO_NATIVE_OS") && i < (int)std::size(kBuilds); i++)
            if (Matches(f, kBuilds[i]))
            {
                s_reset.build = i;
                if (kBuilds[i].kind)
                    s_reset.params = (Read32(f + 4 * kBuilds[i].hi) << 16) +
                                     (uint32_t)(int16_t)(Read32(f + 4 * kBuilds[i].lo) & 0xFFFF);
                break;
            }
        LOG_INFO("native OS: OSGetResetCode {}", s_reset.build >= 0 ? "natively" : "stays the game's");
    }
    if (s_reset.build < 0)
    {
        PPC_ORIGINAL(OSGetResetCode);
        return;
    }
    if (kBuilds[s_reset.build].kind == 0)
        ctx.r[3] = Read8(0x800030E2) ? 0x80000000u : (PI_Read32(0x24) & ~7u) >> 3;   // (a reset the game made)
    else
        ctx.r[3] = Read32(s_reset.params) ? (Read32(s_reset.params + 4) | 0x80000000u) : PI_Read32(0x24) >> 3;
}

// Another program in main.dol's place (game_addrs.h): its reset button / switch / code functions are checked again there, not
// called at the old program's addresses
ON_PROGRAM_SWITCH(NativeOsProgramSwitched)
{
    s_rb = decltype(s_rb){};
    s_rs = decltype(s_rs){};
    s_reset = decltype(s_reset){};
}
