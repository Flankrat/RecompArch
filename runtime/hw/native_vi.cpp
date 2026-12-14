// SPDX-License-Identifier: GPL-2.0-only
// The video layer's retrace interrupt, natively (docs/fully-native.md: the video / VI layer).
//
// Every frame the video interface interrupts the CPU at the retrace (and, if a game asked, at a
// beam position); the OS calls the VI library's __VIRetraceHandler, which reads the four display
// interrupt registers (0xCC002030-3C: bit 15 of each is its interrupt) and acknowledges the ones
// set, counts the retrace, calls the game's pre-retrace callback, writes the VI registers the
// game changed since the last frame from the library's shadow copy (VIFlush only marks them:
// the framebuffer addresses, the timing, the mode), calls the post-retrace callback and wakes
// the threads waiting in VIWaitForRetrace. For a mode change that must land on an even field
// it first asks getCurrentFieldEvenOdd, which reads the beam position (0x2C, 0x2E).
// That was 8 to 12 register accesses a frame through the game's code in every game.
//
// Natively the same steps run here, against the runtime's VI (VI_Read16 / VI_Write16) and the
// library's own variables (its small data and its static block, which holds the shadow
// registers), with the game's own OS calls (OSClearContext, OSSetCurrentContext,
// OSWakeupThread), its VI helpers (__VIGetCurrentPosition, SIRefreshSamplingRate) and callbacks,
// on a stack frame of the same size the library's handler makes (its exception context lives in
// it). The GameCube SDK's three builds below are checked word for word (22 games); any other (the
// Wii SDK's, a few others) runs the game's. RECOMP_NO_NATIVE_VI: the game's own (a test aid).
#include "hw.h"
#include "../kernel/memory.h"
#include "../game_addrs.h"
#include "../cpu/cpu.h"
#include "../log.h"

#include <cstdlib>
#include <iterator>

namespace {

constexpr uint32_t kBl = 0xFC000003;
// { word, mask } (toolbox fn_shapes.py + shape_table.py, Dec 14 2026). Masked: the bl targets,
// the static block's address (a lis and its addi) and the small-data offsets (r13)
const uint32_t kRetrace0[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3C60CC00, ~0u }, { 0x90010004, ~0u }, { 0x38A32000, ~0u }, { 0x3C600000, 0xFFFF0000 },
    { 0x9421FD08, ~0u }, { 0x38E00000, ~0u }, { 0xBF6102E4, ~0u }, { 0x3BC40000, ~0u }, { 0x3BE30000, 0xFFFF0000 },
    { 0xA4C50030, ~0u }, { 0x54C00421, ~0u }, { 0x41820010, ~0u }, { 0x54C0045E, ~0u }, { 0xB0050000, ~0u },
    { 0x60E70001, ~0u }, { 0x3C60CC00, ~0u }, { 0xA4832034, ~0u }, { 0x54800421, ~0u }, { 0x41820010, ~0u },
    { 0x5480045E, ~0u }, { 0xB0030000, ~0u }, { 0x60E70002, ~0u }, { 0x3C60CC00, ~0u }, { 0xA4832038, ~0u },
    { 0x54800421, ~0u }, { 0x41820010, ~0u }, { 0x5480045E, ~0u }, { 0xB0030000, ~0u }, { 0x60E70004, ~0u },
    { 0x3C60CC00, ~0u }, { 0xA483203C, ~0u }, { 0x54800421, ~0u }, { 0x41820010, ~0u }, { 0x5480045E, ~0u },
    { 0xB0030000, ~0u }, { 0x60E70008, ~0u }, { 0x54E0077B, ~0u }, { 0x4082000C, ~0u }, { 0x54E00739, ~0u },
    { 0x41820054, ~0u }, { 0x38610018, ~0u }, { 0x48000001, kBl }, { 0x38610018, ~0u }, { 0x48000001, kBl },
    { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x41820024, ~0u }, { 0x38610016, ~0u }, { 0x38810014, ~0u },
    { 0x48000001, kBl }, { 0x818D0000, 0xFFFF0000 }, { 0xA8610016, ~0u }, { 0x7D8803A6, ~0u }, { 0xA8810014, ~0u },
    { 0x4E800021, ~0u }, { 0x38610018, ~0u }, { 0x48000001, kBl }, { 0x7FC3F378, ~0u }, { 0x48000001, kBl },
    { 0x48000170, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x38610018, ~0u }, { 0x38040001, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x48000001, kBl }, { 0x38610018, ~0u }, { 0x48000001, kBl }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u },
    { 0x41820010, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x28000000, ~0u }, { 0x418200F4, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000001, ~0u }, { 0x40820010, ~0u },
    { 0x48000001, kBl }, { 0x28030000, ~0u }, { 0x418200C4, ~0u }, { 0x3C60CC00, ~0u }, { 0x3BA32000, ~0u },
    { 0x48000078, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x38A00020, ~0u }, { 0x836D0000, 0xFFFF0000 }, { 0x389B0000, ~0u },
    { 0x48000001, kBl }, { 0x7C840034, ~0u }, { 0x2C040020, ~0u }, { 0x3800FFFF, ~0u }, { 0x7F600038, ~0u },
    { 0x40800008, ~0u }, { 0x4800000C, ~0u }, { 0x7C030034, ~0u }, { 0x38830020, ~0u }, { 0x5486083C, ~0u },
    { 0x7C7F3214, ~0u }, { 0xA0030078, ~0u }, { 0x20A4003F, ~0u }, { 0x38600000, ~0u }, { 0x7C1D332E, ~0u },
    { 0x38800001, ~0u }, { 0x48000001, kBl }, { 0x800D0000, 0xFFFF0000 }, { 0x7C6518F8, ~0u }, { 0x7C8420F8, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0x7C002838, ~0u }, { 0x7C632038, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 },
    { 0x800D0000, 0xFFFF0000 }, { 0x38800000, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x7C002278, ~0u }, { 0x7C632278, ~0u },
    { 0x7C600379, ~0u }, { 0x4082FF74, ~0u }, { 0x908D0000, 0xFFFF0000 }, { 0x38800001, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x807F0144, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x807F0118, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 },
    { 0x48000008, ~0u }, { 0x38800000, ~0u }, { 0x2C040000, ~0u }, { 0x41820010, ~0u }, { 0x38000000, ~0u },
    { 0x900D0000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x4182001C, ~0u },
    { 0x38610018, ~0u }, { 0x48000001, kBl }, { 0x818D0000, 0xFFFF0000 }, { 0x806D0000, 0xFFFF0000 }, { 0x7D8803A6, ~0u },
    { 0x4E800021, ~0u }, { 0x386D0000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x38610018, ~0u }, { 0x48000001, kBl },
    { 0x7FC3F378, ~0u }, { 0x48000001, kBl }, { 0xBB6102E4, ~0u }, { 0x800102FC, ~0u }, { 0x382102F8, ~0u },
    { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kRetrace1[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3C60CC00, ~0u }, { 0x90010004, ~0u }, { 0x38A32000, ~0u }, { 0x3C600000, 0xFFFF0000 },
    { 0x9421FD08, ~0u }, { 0x38E00000, ~0u }, { 0xBF6102E4, ~0u }, { 0x3BC40000, ~0u }, { 0x3BE30000, 0xFFFF0000 },
    { 0xA4C50030, ~0u }, { 0x54C00421, ~0u }, { 0x41820010, ~0u }, { 0x54C0045E, ~0u }, { 0xB0050000, ~0u },
    { 0x60E70001, ~0u }, { 0x3C60CC00, ~0u }, { 0xA4832034, ~0u }, { 0x54800421, ~0u }, { 0x41820010, ~0u },
    { 0x5480045E, ~0u }, { 0xB0030000, ~0u }, { 0x60E70002, ~0u }, { 0x3C60CC00, ~0u }, { 0xA4832038, ~0u },
    { 0x54800421, ~0u }, { 0x41820010, ~0u }, { 0x5480045E, ~0u }, { 0xB0030000, ~0u }, { 0x60E70004, ~0u },
    { 0x3C60CC00, ~0u }, { 0xA483203C, ~0u }, { 0x54800421, ~0u }, { 0x41820010, ~0u }, { 0x5480045E, ~0u },
    { 0xB0030000, ~0u }, { 0x60E70008, ~0u }, { 0x54E0077B, ~0u }, { 0x4082000C, ~0u }, { 0x54E00739, ~0u },
    { 0x41820010, ~0u }, { 0x7FC3F378, ~0u }, { 0x48000001, kBl }, { 0x48000168, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x38610018, ~0u }, { 0x38040001, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x38610018, ~0u },
    { 0x48000001, kBl }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x418200EC, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x28000001, ~0u }, { 0x40820010, ~0u }, { 0x48000001, kBl }, { 0x28030000, ~0u },
    { 0x418200BC, ~0u }, { 0x3C60CC00, ~0u }, { 0x3BA32000, ~0u }, { 0x48000078, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x38A00020, ~0u }, { 0x836D0000, 0xFFFF0000 }, { 0x389B0000, ~0u }, { 0x48000001, kBl }, { 0x7C840034, ~0u },
    { 0x2C040020, ~0u }, { 0x3800FFFF, ~0u }, { 0x7F600038, ~0u }, { 0x40800008, ~0u }, { 0x4800000C, ~0u },
    { 0x7C030034, ~0u }, { 0x38830020, ~0u }, { 0x5486083C, ~0u }, { 0x7C7F3214, ~0u }, { 0xA0030078, ~0u },
    { 0x20A4003F, ~0u }, { 0x38600000, ~0u }, { 0x7C1D332E, ~0u }, { 0x38800001, ~0u }, { 0x48000001, kBl },
    { 0x800D0000, 0xFFFF0000 }, { 0x7C6518F8, ~0u }, { 0x7C8420F8, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x7C002838, ~0u },
    { 0x7C632038, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 }, { 0x800D0000, 0xFFFF0000 }, { 0x38800000, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0x7C002278, ~0u }, { 0x7C632278, ~0u }, { 0x7C600379, ~0u }, { 0x4082FF74, ~0u },
    { 0x908D0000, 0xFFFF0000 }, { 0x38600001, ~0u }, { 0x801F0144, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x801F0118, ~0u },
    { 0x900D0000, 0xFFFF0000 }, { 0x48000008, ~0u }, { 0x38600000, ~0u }, { 0x2C030000, ~0u }, { 0x41820010, ~0u },
    { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u },
    { 0x4182001C, ~0u }, { 0x38610018, ~0u }, { 0x48000001, kBl }, { 0x818D0000, 0xFFFF0000 }, { 0x806D0000, 0xFFFF0000 },
    { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u }, { 0x386D0000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x38610018, ~0u },
    { 0x48000001, kBl }, { 0x7FC3F378, ~0u }, { 0x48000001, kBl }, { 0xBB6102E4, ~0u }, { 0x800102FC, ~0u },
    { 0x382102F8, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kRetrace5[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3C60CC00, ~0u }, { 0x90010004, ~0u }, { 0x38C00000, ~0u }, { 0x9421FD08, ~0u },
    { 0xBF6102E4, ~0u }, { 0x3BC40000, ~0u }, { 0xA4A32030, ~0u }, { 0x54A00421, ~0u }, { 0x41820010, ~0u },
    { 0x54A0045E, ~0u }, { 0xB0030000, ~0u }, { 0x60C60001, ~0u }, { 0x3C60CC00, ~0u }, { 0xA4832034, ~0u },
    { 0x54800421, ~0u }, { 0x41820010, ~0u }, { 0x5480045E, ~0u }, { 0xB0030000, ~0u }, { 0x60C60002, ~0u },
    { 0x3C60CC00, ~0u }, { 0xA4832038, ~0u }, { 0x54800421, ~0u }, { 0x41820010, ~0u }, { 0x5480045E, ~0u },
    { 0xB0030000, ~0u }, { 0x60C60004, ~0u }, { 0x3C60CC00, ~0u }, { 0xA483203C, ~0u }, { 0x54800421, ~0u },
    { 0x41820010, ~0u }, { 0x5480045E, ~0u }, { 0xB0030000, ~0u }, { 0x60C60008, ~0u }, { 0x54C0077B, ~0u },
    { 0x4082000C, ~0u }, { 0x54C00739, ~0u }, { 0x41820010, ~0u }, { 0x7FC3F378, ~0u }, { 0x48000001, kBl },
    { 0x4800015C, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x38610018, ~0u }, { 0x38040001, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x48000001, kBl }, { 0x38610018, ~0u }, { 0x48000001, kBl }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u },
    { 0x41820010, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x28000000, ~0u }, { 0x418200E0, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000001, ~0u }, { 0x40820010, ~0u },
    { 0x48000001, kBl }, { 0x28030000, ~0u }, { 0x418200B4, ~0u }, { 0x3C800000, 0xFFFF0000 }, { 0x3C60CC00, ~0u },
    { 0x3BE40000, 0xFFFF0000 }, { 0x3BA32000, ~0u }, { 0x48000078, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x38A00020, ~0u },
    { 0x836D0000, 0xFFFF0000 }, { 0x389B0000, ~0u }, { 0x48000001, kBl }, { 0x7C840034, ~0u }, { 0x2C040020, ~0u },
    { 0x3800FFFF, ~0u }, { 0x7F600038, ~0u }, { 0x40800008, ~0u }, { 0x4800000C, ~0u }, { 0x7C030034, ~0u },
    { 0x38830020, ~0u }, { 0x5486083C, ~0u }, { 0x7C7F3214, ~0u }, { 0xA0030000, ~0u }, { 0x20A4003F, ~0u },
    { 0x38600000, ~0u }, { 0x7C1D332E, ~0u }, { 0x38800001, ~0u }, { 0x48000001, kBl }, { 0x800D0000, 0xFFFF0000 },
    { 0x7C6518F8, ~0u }, { 0x7C8420F8, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x7C002838, ~0u }, { 0x7C632038, ~0u },
    { 0x906D0000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 }, { 0x800D0000, 0xFFFF0000 }, { 0x38800000, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x7C002278, ~0u }, { 0x7C632278, ~0u }, { 0x7C600379, ~0u }, { 0x4082FF74, ~0u }, { 0x908D0000, 0xFFFF0000 },
    { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u }, { 0x4182000C, ~0u },
    { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x4182001C, ~0u },
    { 0x38610018, ~0u }, { 0x48000001, kBl }, { 0x818D0000, 0xFFFF0000 }, { 0x806D0000, 0xFFFF0000 }, { 0x7D8803A6, ~0u },
    { 0x4E800021, ~0u }, { 0x386D0000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x38610018, ~0u }, { 0x48000001, kBl },
    { 0x7FC3F378, ~0u }, { 0x48000001, kBl }, { 0xBB6102E4, ~0u }, { 0x800102FC, ~0u }, { 0x382102F8, ~0u },
    { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kFieldEvenOdd[][2] = {
    { 0x3C60CC00, ~0u }, { 0x38E32000, ~0u }, { 0xA407002C, ~0u }, { 0x38832000, ~0u }, { 0x5405057E, ~0u },
    { 0xA0070000, ~0u }, { 0x7CA62B78, ~0u }, { 0xA064002E, ~0u }, { 0x5405057E, ~0u }, { 0x7C062840, ~0u },
    { 0x5463057E, ~0u }, { 0x4082FFE8, ~0u }, { 0x80CD0000, 0xFFFF0000 }, { 0x3805FFFF, ~0u }, { 0x3883FFFF, ~0u },
    { 0xA066001A, ~0u }, { 0x5405083C, ~0u }, { 0xA0060018, ~0u }, { 0x7C641B96, ~0u }, { 0x7C651A14, ~0u },
    { 0x7C030040, ~0u }, { 0x4080000C, ~0u }, { 0x38600001, ~0u }, { 0x4E800020, ~0u }, { 0x38600000, ~0u },
    { 0x4E800020, ~0u } };

// One build of __VIRetraceHandler: its words and, by word index, where each of its variables'
// loads or stores and each of its calls is (0: the build hasn't it)
struct RetraceShape
{
    const uint32_t (*table)[2];
    size_t n;
    uint8_t blockHi, blockLo;
    uint16_t shadow;   // the shadow registers' offset in the static block
    // small data
    uint8_t positionCb, count, preCb, flush, mode, changedHi, changedLo, postCb, queue;
    uint8_t copyNextFrom, copyNextTo, copyTiming, copyTvMode;   // (stores after the flush)
    // calls
    uint8_t clear, set, getPosition, evenOdd, refresh, wakeup;
};
// 0: 2003-2005 (Thousand-Year Door, Pokemon XD, Rebel Strike, Spider-Man 2, Call of Duty 1 and 2,
//    TimeSplitters Future Perfect, Batman Begins, ... 13): a beam-position callback, three
//    variables copied after the flush
// 1: 2001-2002 (Melee, Super Mario Sunshine, Star Fox Adventures, Animal Crossing, Clone Wars,
//    4x4 Evolution 2): no position callback, two copied
// 5: the first SDK (Pikmin, Luigi's Mansion, Rogue Leader): the shadow copy in its own block,
//    nothing copied, no SIRefreshSamplingRate
const RetraceShape kShapes[] = {
    { kRetrace0, std::size(kRetrace0), 4, 9, 0x78, 45, 61, 68, 74, 77, 86, 88, 137, 146, 124, 129, 126, 128, 65, 67, 50, 80, 136, 147 },
    { kRetrace1, std::size(kRetrace1), 4, 9, 0x78, 0, 44, 51, 57, 60, 69, 71, 118, 127, 0, 0, 108, 110, 48, 50, 0, 63, 117, 128 },
    { kRetrace5, std::size(kRetrace5), 63, 65, 0, 0, 41, 48, 54, 57, 68, 70, 112, 121, 0, 0, 0, 0, 45, 47, 0, 60, 0, 122 },
};

bool Matches(uint32_t f, const uint32_t (*table)[2], size_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if ((Read32(f + 4 * i) & table[i][1]) != table[i][0]) return false;
    return true;
}

uint32_t BlTarget(uint32_t at)
{
    const uint32_t bl = Read32(at);
    return at + (uint32_t)(((int32_t)(bl << 6)) >> 6 & ~3);
}

// A small-data variable's address from the load/store at word i of the function at f
uint32_t Sda(const PPCContext& ctx, uint32_t f, uint32_t i)
{
    return (uint32_t)ctx.r[13] + (uint32_t)(int16_t)(Read32(f + 4 * i) & 0xFFFF);
}

// A game function called from here, with up to two arguments; its result (r3)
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

bool NoNative() { return getenv("RECOMP_NO_NATIVE_VI") != nullptr; }

// The handler's variables and calls in this game (addresses; 0: not in its build)
struct Retrace
{
    bool scanned = false, ok = false;
    uint32_t block = 0, shadow = 0;
    uint32_t positionCb = 0, count = 0, preCb = 0, flush = 0, mode = 0, changedHi = 0, changedLo = 0, postCb = 0, queue = 0;
    uint32_t copyNextFrom = 0, copyNextTo = 0, copyTiming = 0, copyTvMode = 0;
    uint32_t clear = 0, set = 0, getPosition = 0, evenOdd = 0, refresh = 0, wakeup = 0;
} s_rt;

void ScanRetrace(const PPCContext& ctx, uint32_t f)
{
    s_rt.scanned = true;
    if (!f) return;
    if (NoNative())
    {
        LOG_INFO("native VI: __VIRetraceHandler stays the game's (RECOMP_NO_NATIVE_VI)");
        return;
    }
    for (const RetraceShape& sh : kShapes)
    {
        if (!Matches(f, sh.table, sh.n)) continue;
        Retrace& r = s_rt;
        auto sda = [&](uint8_t i) { return i ? Sda(ctx, f, i) : 0; };
        auto bl = [&](uint8_t i) { return i ? BlTarget(f + 4 * i) : 0; };
        r.block = (Read32(f + 4 * sh.blockHi) << 16) + (uint32_t)(int16_t)(Read32(f + 4 * sh.blockLo) & 0xFFFF);
        r.shadow = r.block + sh.shadow;
        r.positionCb = sda(sh.positionCb);
        r.count = sda(sh.count);
        r.preCb = sda(sh.preCb);
        r.flush = sda(sh.flush);
        r.mode = sda(sh.mode);
        r.changedHi = sda(sh.changedHi);
        r.changedLo = sda(sh.changedLo);
        r.postCb = sda(sh.postCb);
        r.queue = sda(sh.queue);
        r.copyNextFrom = sda(sh.copyNextFrom);
        r.copyNextTo = sda(sh.copyNextTo);
        r.copyTiming = sda(sh.copyTiming);
        r.copyTvMode = sda(sh.copyTvMode);
        r.clear = bl(sh.clear);
        r.set = bl(sh.set);
        r.getPosition = bl(sh.getPosition);
        r.evenOdd = bl(sh.evenOdd);
        r.refresh = bl(sh.refresh);
        r.wakeup = bl(sh.wakeup);
        r.ok = true;
        LOG_INFO("native VI: __VIRetraceHandler natively (build {}, its block at {:08x})", &sh - kShapes, r.block);
        return;
    }
    LOG_INFO("native VI: __VIRetraceHandler stays the game's (not an SDK build RecompArch knows, at {:08x})", f);
}

} // namespace

// void __VIRetraceHandler(__OSInterrupt interrupt, OSContext* context)
PPC_OVERRIDE(__VIRetraceHandler)
{
    if (!s_rt.scanned) ScanRetrace(ctx, GameAddr(GA::__VIRetraceHandler));
    if (!s_rt.ok)
    {
        PPC_ORIGINAL(__VIRetraceHandler);
        return;
    }
    const Retrace& r = s_rt;
    const uint32_t context = (uint32_t)ctx.r[4];

    // which display interrupts came: each acknowledged (its bit 15 cleared)
    uint32_t reason = 0;
    for (uint32_t i = 0; i < 4; i++)
    {
        const uint16_t v = VI_Read16(0x30 + 4 * i);
        if (v & 0x8000)
        {
            VI_Write16(0x30 + 4 * i, v & 0x7FFF);
            reason |= 1u << i;
        }
    }

    // the handler's stack frame (760 bytes, as the library's): its exception context at +24, the
    // beam position's x and y at +22 and +20
    const uint32_t sp = (uint32_t)ctx.r[1], frame = sp - 760, exc = frame + 24;
    Write32(frame, sp);   // (the back chain)
    ctx.r[1] = frame;
    auto useOwnContext = [&] {
        CallGame(ctx, base, r.clear, exc);
        CallGame(ctx, base, r.set, exc);
    };

    if (reason & 0xC)   // display interrupt 2 or 3: the game's beam-position callback (where the SDK has one)
    {
        if (r.positionCb)
        {
            useOwnContext();
            if (Read32(r.positionCb))
            {
                CallGame(ctx, base, r.getPosition, frame + 22, frame + 20);
                CallGame(ctx, base, Read32(r.positionCb), (uint32_t)(int32_t)(int16_t)Read16(frame + 22),
                         (uint32_t)(int32_t)(int16_t)Read16(frame + 20));
            }
            CallGame(ctx, base, r.clear, exc);
        }
        CallGame(ctx, base, r.set, context);
        ctx.r[1] = sp;
        return;
    }

    // a retrace
    Write32(r.count, Read32(r.count) + 1);
    useOwnContext();
    if (const uint32_t cb = Read32(r.preCb)) CallGame(ctx, base, cb, Read32(r.count));
    if (Read32(r.flush))
    {
        // (a change for the even field waits while the beam is in the odd one)
        if (Read32(r.mode) == 1 && CallGame(ctx, base, r.evenOdd) == 0)
            ;
        else
        {
            // the changed registers written from the shadow copy, the lowest-numbered first
            uint64_t changed = ((uint64_t)Read32(r.changedHi) << 32) | Read32(r.changedLo);
            while (changed)
            {
                const uint32_t reg = (uint32_t)__builtin_clzll(changed);   // (the register number: bit 63 is register 0)
                VI_Write16(2 * reg, Read16(r.shadow + 2 * reg));
                changed &= ~(1ull << (63 - reg));
            }
            Write32(r.changedHi, 0);
            Write32(r.changedLo, 0);
            Write32(r.mode, 0);
            // the new timing and TV mode are the current ones now (the 2001+ SDKs)
            if (r.copyTiming) Write32(r.copyTiming, Read32(r.block + 0x144));
            if (r.copyTvMode) Write32(r.copyTvMode, Read32(r.block + 0x118));
            if (r.copyNextTo) Write32(r.copyNextTo, Read32(r.copyNextFrom));
            Write32(r.flush, 0);
            if (r.refresh) CallGame(ctx, base, r.refresh);   // SIRefreshSamplingRate
        }
    }
    if (Read32(r.postCb))
    {
        CallGame(ctx, base, r.clear, exc);
        CallGame(ctx, base, Read32(r.postCb), Read32(r.count));
    }
    CallGame(ctx, base, r.wakeup, r.queue);   // VIWaitForRetrace's threads
    CallGame(ctx, base, r.clear, exc);
    CallGame(ctx, base, r.set, context);
    ctx.r[1] = sp;
}

// static u32 getCurrentFieldEvenOdd(void): whether the beam is in the even field (1) or the odd
// one (0), from its line and position (read until the line is steady) and the current timing's
// lines per field
PPC_OVERRIDE(getCurrentFieldEvenOdd)
{
    static int state = -1;
    static uint32_t timingVar = 0;
    if (state < 0)
    {
        const uint32_t f = GameAddr(GA::getCurrentFieldEvenOdd);
        state = f && !NoNative() && Matches(f, kFieldEvenOdd, std::size(kFieldEvenOdd));
        if (state) timingVar = Sda(ctx, f, 12);
        LOG_INFO("native VI: getCurrentFieldEvenOdd {}", state ? "natively" : "stays the game's");
    }
    if (!state)
    {
        PPC_ORIGINAL(getCurrentFieldEvenOdd);
        return;
    }
    uint32_t line = VI_Read16(0x2C) & 0x7FF, prev, pos;
    do
    {
        prev = line;
        line = VI_Read16(0x2C) & 0x7FF;
        pos = VI_Read16(0x2E) & 0x7FF;
    } while (prev != line);
    const uint32_t timing = Read32(timingVar), perLine = Read16(timing + 0x1A), half = Read16(timing + 0x18);
    const uint32_t at = 2 * (line - 1) + (perLine ? (pos - 1) / perLine : 0);
    ctx.r[3] = at < half ? 1 : 0;
}
