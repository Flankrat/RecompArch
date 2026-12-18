// SPDX-License-Identifier: GPL-2.0-or-later
// (the native layer's state about the game's code is kept per program: game_addrs.h)
#define PPC_OVERRIDE_MODE PER_PROGRAM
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
// it). The GameCube SDK's three builds below (22 games), the Wii SDK's two (8 games: below,
// RetraceWii) and an early Wii one (Excite Truck: RetraceWiiEarly) are checked word for word;
// any other runs the game's. RECOMP_NO_NATIVE_VI: the game's own (a test aid).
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
// Shape 4: 2002 (Enter the Matrix, Batman: Dark Tomorrow, the Ocarina of Time MultiPack disc):
// shape 1 with the third copy after the flush (as shape 0 has), two words more from word 107
const uint32_t kRetrace4[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3C60CC00, ~0u }, { 0x90010004, ~0u }, { 0x38A32000, ~0u }, { 0x3C600000, 0xFFFF0000 },
    { 0x9421FD08, ~0u }, { 0x38E00000, ~0u }, { 0xBF6102E4, ~0u }, { 0x3BC40000, ~0u }, { 0x3BE30000, 0xFFFF0000 },
    { 0xA4C50030, ~0u }, { 0x54C00421, ~0u }, { 0x41820010, ~0u }, { 0x54C0045E, ~0u }, { 0xB0050000, ~0u },
    { 0x60E70001, ~0u }, { 0x3C60CC00, ~0u }, { 0xA4832034, ~0u }, { 0x54800421, ~0u }, { 0x41820010, ~0u },
    { 0x5480045E, ~0u }, { 0xB0030000, ~0u }, { 0x60E70002, ~0u }, { 0x3C60CC00, ~0u }, { 0xA4832038, ~0u },
    { 0x54800421, ~0u }, { 0x41820010, ~0u }, { 0x5480045E, ~0u }, { 0xB0030000, ~0u }, { 0x60E70004, ~0u },
    { 0x3C60CC00, ~0u }, { 0xA483203C, ~0u }, { 0x54800421, ~0u }, { 0x41820010, ~0u }, { 0x5480045E, ~0u },
    { 0xB0030000, ~0u }, { 0x60E70008, ~0u }, { 0x54E0077B, ~0u }, { 0x4082000C, ~0u }, { 0x54E00739, ~0u },
    { 0x41820010, ~0u }, { 0x7FC3F378, ~0u }, { 0x48000001, kBl }, { 0x48000170, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x38610018, ~0u }, { 0x38040001, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x38610018, ~0u },
    { 0x48000001, kBl }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x418200F4, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x28000001, ~0u }, { 0x40820010, ~0u }, { 0x48000001, kBl }, { 0x28030000, ~0u },
    { 0x418200C4, ~0u }, { 0x3C60CC00, ~0u }, { 0x3BA32000, ~0u }, { 0x48000078, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x38A00020, ~0u }, { 0x836D0000, 0xFFFF0000 }, { 0x389B0000, ~0u }, { 0x48000001, kBl }, { 0x7C840034, ~0u },
    { 0x2C040020, ~0u }, { 0x3800FFFF, ~0u }, { 0x7F600038, ~0u }, { 0x40800008, ~0u }, { 0x4800000C, ~0u },
    { 0x7C030034, ~0u }, { 0x38830020, ~0u }, { 0x5486083C, ~0u }, { 0x7C7F3214, ~0u }, { 0xA0030078, ~0u },
    { 0x20A4003F, ~0u }, { 0x38600000, ~0u }, { 0x7C1D332E, ~0u }, { 0x38800001, ~0u }, { 0x48000001, kBl },
    { 0x800D0000, 0xFFFF0000 }, { 0x7C6518F8, ~0u }, { 0x7C8420F8, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x7C002838, ~0u },
    { 0x7C632038, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 }, { 0x800D0000, 0xFFFF0000 }, { 0x38800000, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0x7C002278, ~0u }, { 0x7C632278, ~0u }, { 0x7C600379, ~0u }, { 0x4082FF74, ~0u },
    { 0x908D0000, 0xFFFF0000 }, { 0x38800001, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x807F0144, ~0u }, { 0x906D0000, 0xFFFF0000 },
    { 0x807F0118, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 }, { 0x48000008, ~0u }, { 0x38800000, ~0u },
    { 0x2C040000, ~0u }, { 0x41820010, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x48000001, kBl },
    { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x4182001C, ~0u }, { 0x38610018, ~0u }, { 0x48000001, kBl },
    { 0x818D0000, 0xFFFF0000 }, { 0x806D0000, 0xFFFF0000 }, { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u }, { 0x386D0000, 0xFFFF0000 },
    { 0x48000001, kBl }, { 0x38610018, ~0u }, { 0x48000001, kBl }, { 0x7FC3F378, ~0u }, { 0x48000001, kBl },
    { 0xBB6102E4, ~0u }, { 0x800102FC, ~0u }, { 0x382102F8, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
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
// 4: 2002 (Enter the Matrix, Batman: Dark Tomorrow, the Ocarina of Time MultiPack disc): 1 with
//    the third copy too
// 5: the first SDK (Pikmin, Luigi's Mansion, Rogue Leader): the shadow copy in its own block,
//    nothing copied, no SIRefreshSamplingRate
const RetraceShape kShapes[] = {
    { kRetrace0, std::size(kRetrace0), 4, 9, 0x78, 45, 61, 68, 74, 77, 86, 88, 137, 146, 124, 129, 126, 128, 65, 67, 50, 80, 136, 147 },
    { kRetrace1, std::size(kRetrace1), 4, 9, 0x78, 0, 44, 51, 57, 60, 69, 71, 118, 127, 0, 0, 108, 110, 48, 50, 0, 63, 117, 128 },
    { kRetrace4, std::size(kRetrace4), 4, 9, 0x78, 0, 44, 51, 57, 60, 69, 71, 120, 129, 107, 112, 109, 111, 48, 50, 0, 63, 119, 130 },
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
}

// ---- The Wii SDK's handler. Besides the GameCube one's steps it: counts the retraces where the
// beam wasn't where it should be (a statistic), runs the shadow flush the same way (the shadow
// copy at the start of its block, the new timing and TV mode from the block's HorVer at +240),
// notices the video cable's component bit changing (0xCC00206E) and a TV mode change (a jump
// table: which modes count as "1" for the screen dimming times), applies queued settings (the
// gamma, trap filter, ... helpers, one bit each, highest bit first) and, after the context is
// back, runs the screen saver's dimming state (counting idle retraces against the times above
// and switching the dimming through its helper). All of that is the game's own library state
// and calls; only the VI register accesses (the interrupt registers, the beam position, the
// flush, the cable status) are made here.
#include "native_vi_wii.inc"

// By word index: where each of its variables' loads/stores and each of its calls is
struct WiiShape
{
    const uint32_t (*table)[2];
    size_t n;
    uint16_t blockHi, blockLo, jtHi, jtLo, jtMax, jtZero, jtOne, argHi, argLo;   // (jtMax: the usual; the game's is read)
    // small data
    uint16_t positionCb, count, preCb, missFlag, currTiming, missCount, flush, mode, changedHi, changedLo, copyFrom,
        tvMode, copyTo, dtvPrev, modePrev, dimSetting, lim2, lim3, cntA, cntB, pendFlag, pendMask, postCb, queue,
        f476, f340, f344, setA, setB, lim1, f392, prevA, f396, f452, prevB;
    // calls
    uint16_t clear, set, toXY, refresh, disable, restore, dtvFn, modeFn, helper[8], wakeup, dimFn, idleOff, idleOn;
};
const WiiShape kWiiShapes[] = {
    { kRetraceWii3, std::size(kRetraceWii3), 6, 9, 204, 206, 7, 210, 212, 479, 481,
      47, 73, 80, 86, 100, 106, 109, 112, 142, 143, 172, 201, 180, 193, 216, 229, 237, 247, 270, 271, 272, 278, 329, 338,
      344, 367, 370, 376, 386, 398, 402, 413, 435, 447, 461,
      44, 46, 62, 187, 188, 192, 198, 222, { 306, 308, 310, 312, 314, 316, 318, 320 }, 339, 350, 407, 482 },
    { kRetraceWii2, std::size(kRetraceWii2), 6, 9, 206, 208, 8, 212, 214, 478, 480,
      47, 74, 81, 87, 102, 108, 111, 114, 144, 145, 174, 203, 182, 195, 218, 230, 237, 247, 269, 270, 271, 277, 328, 337,
      343, 366, 369, 375, 385, 397, 401, 412, 434, 446, 460,
      44, 46, 63, 189, 190, 194, 200, 224, { 305, 307, 309, 311, 313, 315, 317, 319 }, 338, 349, 406, 481 },
};

// The handler's variables (addresses) and calls (targets) in this game
struct WiiRetrace
{
    bool ok = false;
    const WiiShape* shape = nullptr;
    uint32_t at = 0, block = 0, jumpTable = 0, idleArg = 0;
    uint32_t jtMax = 0;   // the TV mode switch's last case (the cmplwi before it: 7 or 8; Mario Kart Wii's has 8)
    uint32_t positionCb, count, preCb, missFlag, currTiming, missCount, flush, mode, changedHi, changedLo, copyFrom,
        tvMode, copyTo, dtvPrev, modePrev, dimSetting, lim2, lim3, cntA, cntB, pendFlag, pendMask, postCb, queue,
        f476, f340, f344, setA, setB, lim1, f392, prevA, f396, f452, prevB;
    uint32_t clear, set, toXY, refresh, disable, restore, dtvFn, modeFn, helper[8], wakeup, dimFn, idleOff, idleOn;
} s_wii;

bool ScanWii(const PPCContext& ctx, uint32_t f)
{
    for (const WiiShape& sh : kWiiShapes)
    {
        if (!Matches(f, sh.table, sh.n)) continue;
        WiiRetrace& w = s_wii;
        auto sda = [&](uint16_t i) { return Sda(ctx, f, i); };
        auto bl = [&](uint16_t i) { return BlTarget(f + 4 * i); };
        auto lis = [&](uint16_t hi, uint16_t lo) {
            return (Read32(f + 4 * hi) << 16) + (uint32_t)(int16_t)(Read32(f + 4 * lo) & 0xFFFF);
        };
        w.shape = &sh;
        w.at = f;
        w.block = lis(sh.blockHi, sh.blockLo);
        w.jumpTable = lis(sh.jtHi, sh.jtLo);
        w.jtMax = Read32(f + 4 * (sh.jtHi - 2)) & 0xF;   // (cmplwi r5,N: masked in the table, its N read here)
        w.idleArg = lis(sh.argHi, sh.argLo);
        w.positionCb = sda(sh.positionCb), w.count = sda(sh.count), w.preCb = sda(sh.preCb), w.missFlag = sda(sh.missFlag);
        w.currTiming = sda(sh.currTiming), w.missCount = sda(sh.missCount), w.flush = sda(sh.flush), w.mode = sda(sh.mode);
        w.changedHi = sda(sh.changedHi), w.changedLo = sda(sh.changedLo), w.copyFrom = sda(sh.copyFrom), w.tvMode = sda(sh.tvMode);
        w.copyTo = sda(sh.copyTo), w.dtvPrev = sda(sh.dtvPrev), w.modePrev = sda(sh.modePrev), w.dimSetting = sda(sh.dimSetting);
        w.lim2 = sda(sh.lim2), w.lim3 = sda(sh.lim3), w.cntA = sda(sh.cntA), w.cntB = sda(sh.cntB), w.pendFlag = sda(sh.pendFlag);
        w.pendMask = sda(sh.pendMask), w.postCb = sda(sh.postCb), w.queue = sda(sh.queue), w.f476 = sda(sh.f476);
        w.f340 = sda(sh.f340), w.f344 = sda(sh.f344), w.setA = sda(sh.setA), w.setB = sda(sh.setB), w.lim1 = sda(sh.lim1);
        w.f392 = sda(sh.f392), w.prevA = sda(sh.prevA), w.f396 = sda(sh.f396), w.f452 = sda(sh.f452), w.prevB = sda(sh.prevB);
        w.clear = bl(sh.clear), w.set = bl(sh.set), w.toXY = bl(sh.toXY), w.refresh = bl(sh.refresh), w.disable = bl(sh.disable);
        w.restore = bl(sh.restore), w.dtvFn = bl(sh.dtvFn), w.modeFn = bl(sh.modeFn), w.wakeup = bl(sh.wakeup), w.dimFn = bl(sh.dimFn);
        w.idleOff = bl(sh.idleOff), w.idleOn = bl(sh.idleOn);
        for (int i = 0; i < 8; i++) w.helper[i] = bl(sh.helper[i]);
        w.ok = true;
        LOG_INFO("native VI: __VIRetraceHandler natively (the Wii SDK's build {}, its block at {:08x})", &sh - kWiiShapes, w.block);
        return true;
    }
    return false;
}

// A game function with up to four arguments
uint32_t CallGame4(PPCContext& ctx, uint8_t* base, uint32_t fn, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    ctx.r[5] = c;
    ctx.r[6] = d;
    return CallGame(ctx, base, fn, a, b);
}

// The beam's line and position, read until the line is steady (the order the library reads them)
void BeamPosition(uint32_t& line, uint32_t& pos)
{
    uint32_t prev;
    line = VI_Read16(0x2C) & 0x7FF;
    do
    {
        prev = line;
        pos = VI_Read16(0x2E) & 0x7FF;
        line = VI_Read16(0x2C) & 0x7FF;
    } while (prev != line);
}

void RetraceWii(PPCContext& ctx, uint8_t* base)
{
    const WiiRetrace& w = s_wii;
    const uint32_t context = (uint32_t)ctx.r[4];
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
    // its stack frame (752 bytes): the exception context at +16, the position's x and y at +10 / +8
    const uint32_t sp = (uint32_t)ctx.r[1], frame = sp - 752, exc = frame + 16;
    Write32(frame, sp);
    ctx.r[1] = frame;
    auto clearSet = [&](uint32_t c) {
        CallGame(ctx, base, w.clear, exc);
        CallGame(ctx, base, w.set, c);
    };

    if (reason & 0xC)   // the beam-position interrupts: the position callback
    {
        clearSet(exc);
        if (Read32(w.positionCb))
        {
            uint32_t line, pos;
            BeamPosition(line, pos);
            CallGame4(ctx, base, w.toXY, pos, line, frame + 10, frame + 8);   // __VIDisplayPositionToXY
            CallGame(ctx, base, Read32(w.positionCb), (uint32_t)(int32_t)(int16_t)Read16(frame + 10),
                     (uint32_t)(int32_t)(int16_t)Read16(frame + 8));
        }
        clearSet(context);
        ctx.r[1] = sp;
        return;
    }

    Write32(w.count, Read32(w.count) + 1);
    clearSet(exc);
    if (const uint32_t cb = Read32(w.preCb)) CallGame(ctx, base, cb, Read32(w.count));
    if (Read32(w.missFlag))   // (a retrace where the beam wasn't on line 1 or the field's middle line: counted)
    {
        uint32_t line, pos;
        BeamPosition(line, pos);
        if (line != 1 && line != (uint32_t)(Read16(Read32(w.currTiming) + 24) >> 1) + 1)
            Write32(w.missCount, Read32(w.missCount) + 1);
    }
    if (Read32(w.flush))
    {
        bool done = true;
        if (Read32(w.mode) == 1)   // (getCurrentFieldEvenOdd, inline: wait for the even field)
        {
            uint32_t line, pos;
            BeamPosition(line, pos);
            const uint32_t timing = Read32(w.currTiming), perLine = Read16(timing + 26);
            const uint32_t at = 2 * (line - 1) + (perLine ? (pos - 1) / perLine : 0);
            done = at < Read16(timing + 24);
        }
        if (done)
        {
            uint64_t changed = ((uint64_t)Read32(w.changedHi) << 32) | Read32(w.changedLo);
            while (changed)
            {
                const uint32_t reg = (uint32_t)__builtin_clzll(changed);
                VI_Write16(2 * reg, Read16(w.block + 2 * reg));
                changed &= ~(1ull << (63 - reg));
            }
            Write32(w.changedHi, 0);
            Write32(w.changedLo, 0);
            const uint32_t horVer = w.block + 240;
            Write32(w.mode, 0);
            Write32(w.currTiming, Read32(horVer + 84));
            Write32(w.tvMode, Read32(horVer + 40));
            Write32(w.copyTo, Read32(w.copyFrom));
            Write32(w.flush, 0);
            CallGame(ctx, base, w.refresh);
        }
    }
    // the component cable's bit: a change is passed on
    {
        const uint32_t enabled = CallGame(ctx, base, w.disable);
        const uint32_t dtv = VI_Read16(0x6E) & 3;
        CallGame(ctx, base, w.restore, enabled);
        const uint32_t bit = dtv & 1;
        if (bit != Read32(w.dtvPrev)) CallGame(ctx, base, w.dtvFn, bit);
        Write32(w.dtvPrev, bit);
    }
    // the TV mode, through the library's jump table: 0, 1 or the mode itself
    {
        const uint32_t enabled = CallGame(ctx, base, w.disable);
        const uint32_t tv = Read32(w.tvMode);
        uint32_t kind = tv;
        if (tv <= w.jtMax)
        {
            const uint32_t target = Read32(w.jumpTable + 4 * tv);
            if (target == w.at + 4 * w.shape->jtZero) kind = 0;
            else if (target == w.at + 4 * w.shape->jtOne) kind = 1;
        }
        CallGame(ctx, base, w.restore, enabled);
        if (kind != Read32(w.modePrev))
        {
            CallGame(ctx, base, w.modeFn, kind == 5 ? 1 : 0);
            // the screen saver's times (in retraces) for the dimming setting: 1, 2, other
            const int32_t setting = (int32_t)Read32(w.dimSetting);
            if (kind == 1)
            {
                Write32(w.lim2, setting == 1 ? 30000 : setting == 2 ? 45000 : 15000);
                Write32(w.lim3, 90000);
            }
            else
            {
                Write32(w.lim2, setting == 1 ? 36000 : setting == 2 ? 54000 : 18000);
                Write32(w.lim3, 108000);
            }
            Write32(w.cntA, 0);
            Write32(w.cntB, 0);
        }
        Write32(w.modePrev, kind);
    }
    // queued settings: each bit's helper, the highest bit first
    if (Read32(w.pendFlag))
    {
        while (const uint32_t mask = Read32(w.pendMask))
        {
            const uint32_t bit = 1u << (31 - __builtin_clz(mask));
            if (bit <= 0x80) CallGame(ctx, base, w.helper[__builtin_ctz(bit)]);
            Write32(w.pendMask, Read32(w.pendMask) & ~bit);
        }
        Write32(w.pendFlag, 0);
    }
    if (Read32(w.postCb))
    {
        CallGame(ctx, base, w.clear, exc);
        CallGame(ctx, base, Read32(w.postCb), Read32(w.count));
    }
    CallGame(ctx, base, w.wakeup, w.queue);
    clearSet(context);

    // the screen saver's dimming state (after the context is back, as the library runs it)
    if (Read32(w.f476) == 1 && CallGame4(ctx, base, w.dimFn, 0, 0, 0, 0) == 1)
    {
        Write32(w.f476, 0);
        Write32(w.cntA, 0);
    }
    const uint32_t idle = w.block + 328;   // (10 flags: one clear clears the first)
    for (uint32_t i = 0; i < 10; i++)
        if (!Read32(idle + 4 * i))
        {
            Write32(idle, 0);
            break;
        }
    if (Read32(w.f340) && Read32(w.f344) && Read32(idle))
    {
        if (Read32(w.setA) == 1 && Read32(w.cntA) < 0xFFFFFFFF) Write32(w.cntA, Read32(w.cntA) + 1);
        if (Read32(w.setB) == 1 && Read32(w.cntB) < 0xFFFFFFFF) Write32(w.cntB, Read32(w.cntB) + 1);
    }
    else
    {
        if (Read32(w.cntA) >= Read32(w.lim1)) Write32(w.f392, 1);
        if (Read32(w.cntB) >= Read32(w.lim3)) CallGame(ctx, base, w.idleOff);
        Write32(w.cntA, 0);
        Write32(w.cntB, 0);
        Write32(w.lim1, Read32(w.lim2));
    }
    if (Read32(w.prevA) != Read32(w.setA))
    {
        if (Read32(w.setA) == 0 && Read32(w.cntA) >= Read32(w.lim1)) Write32(w.f392, 1);
        Write32(w.cntA, 0);
        Write32(w.lim1, Read32(w.lim2));
    }
    if (Read32(w.cntA) == Read32(w.lim1)) Write32(w.f396, 1);
    if (Read32(w.f392) && CallGame4(ctx, base, w.dimFn, 0, 2, 2, 0) == 1)
    {
        Write32(w.f392, 0);
        Write32(w.f452, 0);
    }
    if (Read32(w.f396) && CallGame4(ctx, base, w.dimFn, 1, 2, 2, 0) == 1)
    {
        Write32(w.f396, 0);
        Write32(w.f452, 1);
    }
    if (Read32(w.prevB) != Read32(w.setB))
    {
        if (Read32(w.setB) == 0 && Read32(w.cntB) >= Read32(w.lim3)) CallGame(ctx, base, w.idleOff);
        Write32(w.cntB, 0);
    }
    if (Read32(w.cntB) == Read32(w.lim3)) CallGame(ctx, base, w.idleOn, w.idleArg, 0);
    Write32(w.f340, 1);
    Write32(w.f344, 1);
    for (uint32_t i = 0; i < 10; i++) Write32(idle + 4 * i, 1);
    Write32(w.prevA, Read32(w.setA));
    Write32(w.prevB, Read32(w.setB));
    if (Read32(w.lim2) > Read32(w.cntA) && !Read32(w.f452)) Write32(w.lim1, Read32(w.lim2));
    ctx.r[1] = sp;
}

// ---- An early Wii SDK build of the handler (Excite Truck: native_vi_wii.inc kRetraceWii7, 467
// words). The same steps in the same order as RetraceWii, but its build differs all through the
// middle, so it has its own path, written from its words:
//   - after acknowledging the display interrupts it reads display interrupt 3's register once more
//     (its value unused);
//   - the flush clears each written register's bit in the changed pair as it goes (a 64-bit shift
//     through the compiler's __shl2i, done here as a C++ shift), with no zeroing after the loop;
//     the shadow copy is at the block's start and its HorVer copy at +120 (Brawl's: +240);
//   - the screen saver's times don't depend on a dimming setting (15000 / 18000 retraces, the
//     long ones 90000 / 108000), and it has no separate current limit: the idle count is checked
//     against the time itself (Brawl's build copies it to a limit it checks), with no "dimmed"
//     flag kept beside the dimming calls;
//   - seven queued-setting helpers (bits 0x01-0x40; 0x80 has none), the dimming helper called
//     with three arguments, the idle flags at the block's +208.
// The variables are named as in RetraceWii's build, so the two can be read side by side.
struct WiiEarlyRetrace
{
    bool ok = false;
    uint32_t at = 0, block = 0, jumpTable = 0, jtMax = 0, idleArg = 0;
    // small data
    uint32_t positionCb, count, preCb, missFlag, currTiming, missCount, flush, mode, changedHi, changedLo, copyFrom,
        tvMode, copyTo, dtvPrev, modePrev, lim2, lim3, cntA, cntB, pendFlag, pendMask, postCb, queue, f476, f340,
        f344, setA, setB, f392, f396, prevA, prevB;
    // calls
    uint32_t clear, set, toXY, refresh, disable, restore, dtvFn, modeFn, helper[7], wakeup, dimFn, idleOff, idleOn;
} s_wiiEarly;

// Its TV mode switch's cases, by word index: the mode is "0", "1" (the third case: the mode itself)
constexpr uint32_t kEarlyJtZero = 210, kEarlyJtOne = 212;

bool ScanWiiEarly(const PPCContext& ctx, uint32_t f)
{
    if (!Matches(f, kRetraceWii7, std::size(kRetraceWii7))) return false;
    WiiEarlyRetrace& w = s_wiiEarly;
    auto sda = [&](uint16_t i) { return Sda(ctx, f, i); };
    auto bl = [&](uint16_t i) { return BlTarget(f + 4 * i); };
    auto lis = [&](uint16_t hi, uint16_t lo) {
        return (Read32(f + 4 * hi) << 16) + (uint32_t)(int16_t)(Read32(f + 4 * lo) & 0xFFFF);
    };
    // (word indices from shape_table.py's listing of the build and its small-data accesses)
    w.at = f;
    w.block = lis(6, 9);
    w.jumpTable = lis(204, 206);
    w.jtMax = Read32(f + 4 * 202) & 0xF;   // (cmplwi r5,7)
    w.idleArg = lis(439, 441);
    w.positionCb = sda(47), w.count = sda(73), w.preCb = sda(80), w.missFlag = sda(86), w.currTiming = sda(100);
    w.missCount = sda(106), w.flush = sda(109), w.mode = sda(112), w.changedHi = sda(142), w.changedLo = sda(143);
    w.copyFrom = sda(172), w.tvMode = sda(201), w.copyTo = sda(180), w.dtvPrev = sda(193), w.modePrev = sda(216);
    w.lim2 = sda(232), w.lim3 = sda(233), w.cntA = sda(241), w.cntB = sda(242), w.pendFlag = sda(243);
    w.pendMask = sda(249), w.postCb = sda(296), w.queue = sda(305), w.f476 = sda(311), w.f340 = sda(334);
    w.f344 = sda(337), w.setA = sda(343), w.setB = sda(353), w.f392 = sda(369), w.f396 = sda(398);
    w.prevA = sda(378), w.prevB = sda(421);
    w.clear = bl(44), w.set = bl(46), w.toXY = bl(62), w.refresh = bl(187), w.disable = bl(188), w.restore = bl(192);
    w.dtvFn = bl(198), w.modeFn = bl(222), w.wakeup = bl(306), w.dimFn = bl(317), w.idleOff = bl(374);
    w.idleOn = bl(442);
    for (int i = 0; i < 7; i++) w.helper[i] = bl(275 + 2 * i);   // (bit 1 << i's helper)
    w.ok = true;
    LOG_INFO("native VI: __VIRetraceHandler natively (the early Wii SDK's build, its block at {:08x})", w.block);
    return true;
}

// A game function with three arguments (r6 left as it is, as the library leaves it)
uint32_t CallGame3(PPCContext& ctx, uint8_t* base, uint32_t fn, uint32_t a, uint32_t b, uint32_t c)
{
    ctx.r[5] = c;
    return CallGame(ctx, base, fn, a, b);
}

void RetraceWiiEarly(PPCContext& ctx, uint8_t* base)
{
    const WiiEarlyRetrace& w = s_wiiEarly;
    const uint32_t context = (uint32_t)ctx.r[4];
    // (its TV mode switch leaves r29 as it came for a mode past its table: kept for that case)
    const uint32_t entryR29 = (uint32_t)ctx.r[29];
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
    (void)VI_Read16(0x3C);   // (display interrupt 3's register read once more; the value isn't used)
    // its stack frame (752 bytes): the exception context at +16, the position's x and y at +10 / +8
    const uint32_t sp = (uint32_t)ctx.r[1], frame = sp - 752, exc = frame + 16;
    Write32(frame, sp);
    ctx.r[1] = frame;
    auto clearSet = [&](uint32_t c) {
        CallGame(ctx, base, w.clear, exc);
        CallGame(ctx, base, w.set, c);
    };

    if (reason & 0xC)   // the beam-position interrupts: the position callback
    {
        clearSet(exc);
        if (Read32(w.positionCb))
        {
            uint32_t line, pos;
            BeamPosition(line, pos);
            CallGame4(ctx, base, w.toXY, pos, line, frame + 10, frame + 8);   // __VIDisplayPositionToXY
            CallGame(ctx, base, Read32(w.positionCb), (uint32_t)(int32_t)(int16_t)Read16(frame + 10),
                     (uint32_t)(int32_t)(int16_t)Read16(frame + 8));
        }
        clearSet(context);
        ctx.r[1] = sp;
        return;
    }

    Write32(w.count, Read32(w.count) + 1);
    clearSet(exc);
    if (const uint32_t cb = Read32(w.preCb)) CallGame(ctx, base, cb, Read32(w.count));
    if (Read32(w.missFlag))   // (a retrace where the beam wasn't on line 1 or the field's middle line: counted)
    {
        uint32_t line, pos;
        BeamPosition(line, pos);
        if (line != 1 && line != (uint32_t)(Read16(Read32(w.currTiming) + 24) >> 1) + 1)
            Write32(w.missCount, Read32(w.missCount) + 1);
    }
    if (Read32(w.flush))
    {
        bool done = true;
        if (Read32(w.mode) == 1)   // (getCurrentFieldEvenOdd, inline: wait for the even field)
        {
            uint32_t line, pos;
            BeamPosition(line, pos);
            const uint32_t timing = Read32(w.currTiming), perLine = Read16(timing + 26);
            const uint32_t at = 2 * (line - 1) + (perLine ? (pos - 1) / perLine : 0);
            done = at < Read16(timing + 24);
        }
        if (done)
        {
            // the changed registers from the shadow copy (the block's start), the lowest-numbered
            // first, each one's bit cleared in the pair right after its write
            while (Read32(w.changedHi) | Read32(w.changedLo))
            {
                const uint32_t hi = Read32(w.changedHi), lo = Read32(w.changedLo);
                const uint32_t reg = hi ? (uint32_t)__builtin_clz(hi) : 32 + (lo ? (uint32_t)__builtin_clz(lo) : 32);
                VI_Write16(2 * reg, Read16(w.block + 2 * reg));
                const uint64_t bit = 1ull << (63 - reg);   // (the library's __shl2i(0, 1, 63 - reg))
                Write32(w.changedLo, Read32(w.changedLo) & ~(uint32_t)bit);
                Write32(w.changedHi, Read32(w.changedHi) & ~(uint32_t)(bit >> 32));
            }
            const uint32_t horVer = w.block + 120;
            Write32(w.mode, 0);
            Write32(w.currTiming, Read32(horVer + 84));
            Write32(w.tvMode, Read32(horVer + 40));
            Write32(w.copyTo, Read32(w.copyFrom));
            Write32(w.flush, 0);
            CallGame(ctx, base, w.refresh);
        }
    }
    // the component cable's bit: a change is passed on
    {
        const uint32_t enabled = CallGame(ctx, base, w.disable);
        const uint32_t dtv = VI_Read16(0x6E) & 3;
        CallGame(ctx, base, w.restore, enabled);
        const uint32_t bit = dtv & 1;
        if (bit != Read32(w.dtvPrev)) CallGame(ctx, base, w.dtvFn, bit);
        Write32(w.dtvPrev, bit);
    }
    // the TV mode, through the library's jump table: 0, 1 or the mode itself
    {
        const uint32_t enabled = CallGame(ctx, base, w.disable);
        const uint32_t tv = Read32(w.tvMode);
        uint32_t kind = entryR29;
        if (tv <= w.jtMax)
        {
            const uint32_t target = Read32(w.jumpTable + 4 * tv);
            kind = target == w.at + 4 * kEarlyJtZero ? 0 : target == w.at + 4 * kEarlyJtOne ? 1 : tv;
        }
        CallGame(ctx, base, w.restore, enabled);
        if (kind != Read32(w.modePrev))
        {
            CallGame(ctx, base, w.modeFn, kind == 5 ? 1 : 0);
            // the screen saver's times (in retraces): fixed in this build
            Write32(w.lim2, kind == 1 ? 15000 : 18000);
            Write32(w.lim3, kind == 1 ? 90000 : 108000);
            Write32(w.cntA, 0);
            Write32(w.cntB, 0);
        }
        Write32(w.modePrev, kind);
    }
    // queued settings: each bit's helper, the highest bit first (0x80 and above: none)
    if (Read32(w.pendFlag))
    {
        while (const uint32_t mask = Read32(w.pendMask))
        {
            const uint32_t bit = 1u << (31 - __builtin_clz(mask));
            if (bit <= 0x40) CallGame(ctx, base, w.helper[__builtin_ctz(bit)]);
            Write32(w.pendMask, Read32(w.pendMask) & ~bit);
        }
        Write32(w.pendFlag, 0);
    }
    if (Read32(w.postCb))
    {
        CallGame(ctx, base, w.clear, exc);
        CallGame(ctx, base, Read32(w.postCb), Read32(w.count));
    }
    CallGame(ctx, base, w.wakeup, w.queue);
    clearSet(context);

    // the screen saver's dimming state (after the context is back, as the library runs it)
    if (Read32(w.f476) == 1 && CallGame3(ctx, base, w.dimFn, 0, 0, 0) == 1)
    {
        Write32(w.f476, 0);
        Write32(w.cntA, 0);
    }
    const uint32_t idle = w.block + 208;   // (10 flags: one clear clears the first)
    for (uint32_t i = 0; i < 10; i++)
        if (!Read32(idle + 4 * i))
        {
            Write32(idle, 0);
            break;
        }
    if (Read32(w.f340) && Read32(w.f344) && Read32(idle))
    {
        if (Read32(w.setA) == 1 && Read32(w.cntA) < 0xFFFFFFFF) Write32(w.cntA, Read32(w.cntA) + 1);
        if (Read32(w.setB) == 1 && Read32(w.cntB) < 0xFFFFFFFF) Write32(w.cntB, Read32(w.cntB) + 1);
    }
    else
    {
        if (Read32(w.cntA) >= Read32(w.lim2)) Write32(w.f392, 1);
        if (Read32(w.cntB) >= Read32(w.lim3)) CallGame(ctx, base, w.idleOff);
        Write32(w.cntA, 0);
        Write32(w.cntB, 0);
    }
    if (Read32(w.prevA) != Read32(w.setA))
    {
        if (Read32(w.setA) == 0 && Read32(w.cntA) >= Read32(w.lim2)) Write32(w.f392, 1);
        Write32(w.cntA, 0);
    }
    if (Read32(w.cntA) == Read32(w.lim2)) Write32(w.f396, 1);
    if (Read32(w.f392) && CallGame3(ctx, base, w.dimFn, 0, 2, 2) == 1) Write32(w.f392, 0);
    if (Read32(w.f396) && CallGame3(ctx, base, w.dimFn, 1, 2, 2) == 1) Write32(w.f396, 0);
    if (Read32(w.prevB) != Read32(w.setB))
    {
        if (Read32(w.setB) == 0 && Read32(w.cntB) >= Read32(w.lim3)) CallGame(ctx, base, w.idleOff);
        Write32(w.cntB, 0);
    }
    if (Read32(w.cntB) == Read32(w.lim3)) CallGame(ctx, base, w.idleOn, w.idleArg, 0);
    Write32(w.f340, 1);
    Write32(w.f344, 1);
    for (uint32_t i = 0; i < 10; i++) Write32(idle + 4 * i, 1);
    Write32(w.prevA, Read32(w.setA));
    Write32(w.prevB, Read32(w.setB));
    ctx.r[1] = sp;
}

} // namespace

// void __VIRetraceHandler(__OSInterrupt interrupt, OSContext* context)
PPC_OVERRIDE(__VIRetraceHandler)
{
    if (!s_rt.scanned)
    {
        const uint32_t f = GameAddr(GA::__VIRetraceHandler);
        ScanRetrace(ctx, f);
        if (f && !s_rt.ok && !NoNative() && !ScanWii(ctx, f) && !ScanWiiEarly(ctx, f))
            LOG_INFO("native VI: __VIRetraceHandler stays the game's (not an SDK build RecompArch knows, at {:08x})", f);
    }
    if (s_wii.ok)
    {
        RetraceWii(ctx, base);
        return;
    }
    if (s_wiiEarly.ok)   // (Excite Truck's early Wii SDK build)
    {
        RetraceWiiEarly(ctx, base);
        return;
    }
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
    PROGRAM_STATICS(state, timingVar);   // (game_addrs.h: checked again in another program)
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

// u32 VIGetNextField(void), the Wii SDK's (11 games): getCurrentFieldEvenOdd's steps inline (the
// beam's line, read until steady, and position; even when the half-line is below the current
// timing's lines per field), then the field after it: flipped, and flipped again by bit 0 of
// the halfword at +10 of a VI library variable (its address masked). Checked word for word (the OS's interrupt calls, words 4 and 27, and the timing
// and shadow registers' addresses masked). Donkey Kong Country Returns calls it some 1,500 times
// a second
namespace {
const uint32_t kNextFieldWii[][2] = {
    { 0x9421FFF0, ~0u }, { 0x7C0802A6, ~0u }, { 0x90010014, ~0u }, { 0x93E1000C, ~0u }, { 0x48000001, kBl },
    { 0x3CA0CC00, ~0u }, { 0xA005202C, ~0u }, { 0x5406057E, ~0u }, { 0xA085202E, ~0u }, { 0x7CC73378, ~0u },
    { 0xA005202C, ~0u }, { 0x5488057E, ~0u }, { 0x5406057E, ~0u }, { 0x7C073040, ~0u }, { 0x4082FFE8, ~0u },
    { 0x80ED0000, 0xFFFF0000 }, { 0x3886FFFF, ~0u }, { 0x5486083C, ~0u }, { 0x38A8FFFF, ~0u }, { 0xA007001A, ~0u },
    { 0xA0870018, ~0u }, { 0x7C050396, ~0u }, { 0x7C060214, ~0u }, { 0x7C800278, ~0u }, { 0x7C000034, ~0u },
    { 0x7C800030, ~0u }, { 0x541F0FFE, ~0u }, { 0x48000001, kBl }, { 0x3C600000, 0xFFFF0000 }, { 0x6BE40001, ~0u },
    { 0x38630000, 0xFFFF0000 }, { 0x83E1000C, ~0u }, { 0xA003000A, ~0u }, { 0x540007FE, ~0u }, { 0x7C830278, ~0u },
    { 0x80010014, ~0u }, { 0x7C0803A6, ~0u }, { 0x38210010, ~0u }, { 0x4E800020, ~0u } };
}

PPC_OVERRIDE(VIGetNextField)
{
    static int state = -1;
    static uint32_t timingVar = 0, shadow = 0;
    PROGRAM_STATICS(state, timingVar, shadow);   // (game_addrs.h: checked again in another program)
    if (state < 0)
    {
        const uint32_t f = GameAddr(GA::VIGetNextField);
        state = f && !NoNative() && Matches(f, kNextFieldWii, std::size(kNextFieldWii));
        if (state)
        {
            timingVar = Sda(ctx, f, 15);
            shadow = (Read32(f + 4 * 28) << 16) + (uint32_t)(int16_t)(Read32(f + 4 * 30) & 0xFFFF);
        }
        LOG_INFO("native VI: VIGetNextField {}", state ? "natively" : "stays the game's");
    }
    if (!state)
    {
        PPC_ORIGINAL(VIGetNextField);
        return;
    }
    uint32_t line = VI_Read16(0x2C) & 0x7FF, prev, pos;
    do
    {
        prev = line;
        pos = VI_Read16(0x2E) & 0x7FF;
        line = VI_Read16(0x2C) & 0x7FF;
    } while (prev != line);
    const uint32_t timing = Read32(timingVar), perLine = Read16(timing + 0x1A), half = Read16(timing + 0x18);
    const uint32_t at = 2 * (line - 1) + (perLine ? (pos - 1) / perLine : 0);
    const uint32_t even = at < half ? 1 : 0;
    ctx.r[3] = (even ^ 1) ^ (Read16(shadow + 10) & 1);
}

// ---- VIGetCurrentLine(void) (vi.c): the line the beam is on, from the beam position (0x2C, 0x2E:
// read until the vertical count holds still) and the current timing (its halves per line and
// half-lines per frame). Need for Speed Most Wanted calls it all the time (175 VI reads a second).
// Four builds (13 GameCube games of 2003-2005, 8 of 2001-2002, Melee's, 13 Wii games), the same
// code scheduled otherwise: each checked word for word (small-data offsets and bl targets
// masked); CurrTiming's small-data word is word 5's in all four. Natively without the game's
// OSDisableInterrupts / OSRestoreInterrupts around the read: the runtime's VI doesn't change
// under it.
namespace {
const uint32_t kCurrentLine0[][2] = {
    { 0x9421FFF0, ~0u }, { 0x7C0802A6, ~0u }, { 0x90010014, ~0u }, { 0x93E1000C, ~0u }, { 0x93C10008, ~0u },
    { 0x83CD0000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x3CA0CC00, ~0u }, { 0xA005202C, ~0u }, { 0x5408057E, ~0u },
    { 0xA085202E, ~0u }, { 0x7D064378, ~0u }, { 0xA005202C, ~0u }, { 0x5487057E, ~0u }, { 0x5408057E, ~0u },
    { 0x7C064040, ~0u }, { 0x4082FFE8, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x38A7FFFF, ~0u }, { 0x38C8FFFF, ~0u },
    { 0xA004001A, ~0u }, { 0x54C4083C, ~0u }, { 0x7C050396, ~0u }, { 0x7FE40214, ~0u }, { 0x48000001, kBl },
    { 0xA01E0018, ~0u }, { 0x7C1F0040, ~0u }, { 0x41800008, ~0u }, { 0x7FE0F850, ~0u }, { 0x57E3F87E, ~0u },
    { 0x83E1000C, ~0u }, { 0x83C10008, ~0u }, { 0x80010014, ~0u }, { 0x7C0803A6, ~0u }, { 0x38210010, ~0u },
    { 0x4E800020, ~0u } };
const uint32_t kCurrentLine1[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FFE0, ~0u }, { 0x93E1001C, ~0u }, { 0x93C10018, ~0u },
    { 0x83ED0000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x3C80CC00, ~0u }, { 0x39042000, ~0u }, { 0xA408002C, ~0u },
    { 0x38A42000, ~0u }, { 0x5406057E, ~0u }, { 0xA0080000, ~0u }, { 0x7CC73378, ~0u }, { 0xA085002E, ~0u },
    { 0x5406057E, ~0u }, { 0x7C073040, ~0u }, { 0x5487057E, ~0u }, { 0x4082FFE8, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x38A7FFFF, ~0u }, { 0x38C6FFFF, ~0u }, { 0xA004001A, ~0u }, { 0x54C4083C, ~0u }, { 0x7C050396, ~0u },
    { 0x7FC40214, ~0u }, { 0x48000001, kBl }, { 0xA01F0018, ~0u }, { 0x7C1E0040, ~0u }, { 0x41800008, ~0u },
    { 0x7FC0F050, ~0u }, { 0x57C3F87E, ~0u }, { 0x80010024, ~0u }, { 0x83E1001C, ~0u }, { 0x83C10018, ~0u },
    { 0x38210020, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kCurrentLine2[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FFF0, ~0u }, { 0x93E1000C, ~0u }, { 0x93C10008, ~0u },
    { 0x83ED0000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x3C80CC00, ~0u }, { 0x39042000, ~0u }, { 0xA408002C, ~0u },
    { 0x38A42000, ~0u }, { 0x5406057E, ~0u }, { 0xA0080000, ~0u }, { 0x7CC73378, ~0u }, { 0xA085002E, ~0u },
    { 0x5406057E, ~0u }, { 0x7C073040, ~0u }, { 0x5487057E, ~0u }, { 0x4082FFE8, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x38A7FFFF, ~0u }, { 0x38C6FFFF, ~0u }, { 0xA004001A, ~0u }, { 0x54C4083C, ~0u }, { 0x7C050396, ~0u },
    { 0x7FC40214, ~0u }, { 0x48000001, kBl }, { 0xA01F0018, ~0u }, { 0x7C1E0040, ~0u }, { 0x41800008, ~0u },
    { 0x7FC0F050, ~0u }, { 0x57C3F87E, ~0u }, { 0x80010014, ~0u }, { 0x83E1000C, ~0u }, { 0x83C10008, ~0u },
    { 0x38210010, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kCurrentLine3[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FFF0, ~0u }, { 0x93E1000C, ~0u }, { 0x93C10008, ~0u },
    { 0x83ED0000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x3C80CC00, ~0u }, { 0x39042000, ~0u }, { 0xA408002C, ~0u },
    { 0x38A42000, ~0u }, { 0x5406057E, ~0u }, { 0xA0080000, ~0u }, { 0x7CC73378, ~0u }, { 0xA085002E, ~0u },
    { 0x5406057E, ~0u }, { 0x7C073040, ~0u }, { 0x5487057E, ~0u }, { 0x4082FFE8, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x38A7FFFF, ~0u }, { 0x38C6FFFF, ~0u }, { 0xA004001A, ~0u }, { 0x54C4083C, ~0u }, { 0x7C050396, ~0u },
    { 0x7FC40214, ~0u }, { 0x48000001, kBl }, { 0xA01F0018, ~0u }, { 0x7C1E0040, ~0u }, { 0x41800008, ~0u },
    { 0x7FC0F050, ~0u }, { 0x80010014, ~0u }, { 0x57C3F87E, ~0u }, { 0x83E1000C, ~0u }, { 0x83C10008, ~0u },
    { 0x7C0803A6, ~0u }, { 0x38210010, ~0u }, { 0x4E800020, ~0u } };
const uint32_t (*const kCurrentLine[])[2] = { kCurrentLine0, kCurrentLine1, kCurrentLine2, kCurrentLine3 };
const size_t kCurrentLineN[] = { std::size(kCurrentLine0), std::size(kCurrentLine1), std::size(kCurrentLine2),
                                 std::size(kCurrentLine3) };
int s_currentLine = -1;      // -1: not checked; 0: not the SDK's; 1: it is
int32_t s_currTiming = 0;    // CurrTiming's small-data offset
}

PPC_OVERRIDE(VIGetCurrentLine)
{
    if (s_currentLine < 0)
    {
        const uint32_t f = GameAddr(GA::VIGetCurrentLine);
        s_currentLine = 0;
        for (size_t s = 0; f && !NoNative() && s < std::size(kCurrentLine) && !s_currentLine; s++)
            s_currentLine = Matches(f, kCurrentLine[s], kCurrentLineN[s]) ? 1 : 0;
        if (s_currentLine) s_currTiming = (int16_t)(Read32(f + 4 * 5) & 0xFFFF);
        LOG_INFO("native VI: VIGetCurrentLine {}", s_currentLine ? "natively" : "stays the game's");
    }
    if (!s_currentLine)
    {
        PPC_ORIGINAL(VIGetCurrentLine);
        return;
    }
    const uint32_t tm = Read32((uint32_t)ctx.r[13] + s_currTiming);
    uint32_t v = VI_Read16(0x2C) & 0x7FF, h, again;
    while (true)
    {
        h = VI_Read16(0x2E) & 0x7FF;
        again = VI_Read16(0x2C) & 0x7FF;
        if (again == v) break;
        v = again;
    }
    const uint32_t hlw = Read16(tm + 26);   // (the timing's half-line width)
    uint32_t halfLine = ((v - 1) << 1) + (hlw ? (h - 1) / hlw : 0);   // (divwu by 0 gives 0 here)
    const uint32_t nhlines = Read16(tm + 24);
    if (halfLine >= nhlines) halfLine -= nhlines;
    ctx.r[3] = halfLine >> 1;
}

// BOOL __VISendI2CData(u8 slaveAddr, u8* data, s32 len), the Wii SDK's: the VI library talks to
// the AV encoder (gamma, closed captions, the video mode) over I2C, bit-banged through the
// Hollywood GPIO (0xCD8000C0 out, 0xC4 direction: bit 14 the clock, bit 15 the data line) with
// OSGetTime busy-waits between the edges: some 230 GPIO register accesses a second in every Wii
// game. The runtime has no AV encoder on that bus (the GPIO input reads idle), so the only
// lasting effects of a transfer are the GPIO lines it leaves behind and the library's two flags,
// and natively only those are made: the first call's init (the data line's sense flag and the
// "set up" flag, small data, both 1), then the stop condition's state, the clock and data lines
// driven (direction | 0xC000), the clock high and the data line high (its bit is the sense flag),
// and TRUE. A device that doesn't acknowledge (the sense flag 1 and the GPIO input's data bit
// set) would fail the transfer: the game's code runs then. Checked word for word, two builds (372
// words: Brawl, Mario Kart Wii, Super Paper Mario, Zero Gravity, Excite Truck, Metroid Prime
// Trilogy; and below)
namespace {
const uint32_t kSendI2C[][2] = {
    { 0x9421FFC0, ~0u }, { 0x7C0802A6, ~0u }, { 0x90010044, ~0u }, { 0x39610040, ~0u }, { 0x48000001, kBl },
    { 0x800D0000, 0xFFFF0000 }, { 0x7C741B78, ~0u }, { 0x7C9D2378, ~0u }, { 0x7CBE2B78, ~0u }, { 0x2C000000, ~0u },
    { 0x40820010, ~0u }, { 0x38000001, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 }, { 0x48000001, kBl },
    { 0x3C80CD80, ~0u }, { 0x7C7F1B78, ~0u }, { 0x800400C4, ~0u }, { 0x5400045E, ~0u }, { 0x6000C000, ~0u },
    { 0x900400C4, ~0u }, { 0x800400C0, ~0u }, { 0x540004A0, ~0u }, { 0x60004000, ~0u }, { 0x900400C0, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x40820014, ~0u }, { 0x800400C0, ~0u }, { 0x5400045E, ~0u },
    { 0x900400C0, ~0u }, { 0x48000014, ~0u }, { 0x800400C0, ~0u }, { 0x5400045E, ~0u }, { 0x60008000, ~0u },
    { 0x900400C0, ~0u }, { 0x48000001, kBl }, { 0x3CA0431C, ~0u }, { 0x7C972378, ~0u }, { 0x7C761B78, ~0u },
    { 0x3F208000, ~0u }, { 0x3B45DE83, ~0u }, { 0x3B000002, ~0u }, { 0x3AA00000, ~0u }, { 0x48000001, kBl },
    { 0x801900F8, ~0u }, { 0x7CD72010, ~0u }, { 0x7C761910, ~0u }, { 0x38A00000, ~0u }, { 0x5400F0BE, ~0u },
    { 0x54C41838, ~0u }, { 0x7C1A0016, ~0u }, { 0x54631838, ~0u }, { 0x50C31F7E, ~0u }, { 0x54068BFE, ~0u },
    { 0x48000001, kBl }, { 0x6C608000, ~0u }, { 0x6EA58000, ~0u }, { 0x7C782010, ~0u }, { 0x7CA50110, ~0u },
    { 0x7CA00110, ~0u }, { 0x7CA500D1, ~0u }, { 0x4082FFB8, ~0u }, { 0x48000001, kBl }, { 0x3CA0431C, ~0u },
    { 0x7C972378, ~0u }, { 0x7C761B78, ~0u }, { 0x3F208000, ~0u }, { 0x3B45DE83, ~0u }, { 0x3B000002, ~0u },
    { 0x3AA00000, ~0u }, { 0x48000001, kBl }, { 0x801900F8, ~0u }, { 0x7CD72010, ~0u }, { 0x7C761910, ~0u },
    { 0x38A00000, ~0u }, { 0x5400F0BE, ~0u }, { 0x54C41838, ~0u }, { 0x7C1A0016, ~0u }, { 0x54631838, ~0u },
    { 0x50C31F7E, ~0u }, { 0x54068BFE, ~0u }, { 0x48000001, kBl }, { 0x6C608000, ~0u }, { 0x6EA58000, ~0u },
    { 0x7C782010, ~0u }, { 0x7CA50110, ~0u }, { 0x7CA00110, ~0u }, { 0x7CA500D1, ~0u }, { 0x4082FFB8, ~0u },
    { 0x7E83A378, ~0u }, { 0x48000001, kBl }, { 0x2C030000, ~0u }, { 0x40820014, ~0u }, { 0x7FE3FB78, ~0u },
    { 0x48000001, kBl }, { 0x38600000, ~0u }, { 0x48000434, ~0u }, { 0x3EC0CD80, ~0u }, { 0x3C60431C, ~0u },
    { 0x801600C4, ~0u }, { 0x3B23DE83, ~0u }, { 0x3F408000, ~0u }, { 0x3B600002, ~0u }, { 0x5400045E, ~0u },
    { 0x3B800000, ~0u }, { 0x6000C000, ~0u }, { 0x901600C4, ~0u }, { 0x48000294, ~0u }, { 0x8A9D0000, ~0u },
    { 0x3AA00000, ~0u }, { 0x3BBD0001, ~0u }, { 0x56800631, ~0u }, { 0x41820034, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x2C000000, ~0u }, { 0x40820014, ~0u }, { 0x801600C0, ~0u }, { 0x5400045E, ~0u }, { 0x901600C0, ~0u },
    { 0x48000044, ~0u }, { 0x801600C0, ~0u }, { 0x5400045E, ~0u }, { 0x60008000, ~0u }, { 0x901600C0, ~0u },
    { 0x48000030, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x40820018, ~0u }, { 0x801600C0, ~0u },
    { 0x5400045E, ~0u }, { 0x60008000, ~0u }, { 0x901600C0, ~0u }, { 0x48000010, ~0u }, { 0x801600C0, ~0u },
    { 0x5400045E, ~0u }, { 0x901600C0, ~0u }, { 0x48000001, kBl }, { 0x7C982378, ~0u }, { 0x7C771B78, ~0u },
    { 0x48000001, kBl }, { 0x801A00F8, ~0u }, { 0x7CD82010, ~0u }, { 0x7C771910, ~0u }, { 0x38A00000, ~0u },
    { 0x5400F0BE, ~0u }, { 0x54C41838, ~0u }, { 0x7C190016, ~0u }, { 0x54631838, ~0u }, { 0x50C31F7E, ~0u },
    { 0x54068BFE, ~0u }, { 0x48000001, kBl }, { 0x6C608000, ~0u }, { 0x6F858000, ~0u }, { 0x7C7B2010, ~0u },
    { 0x7CA50110, ~0u }, { 0x7CA00110, ~0u }, { 0x7CA500D1, ~0u }, { 0x4082FFB8, ~0u }, { 0x801600C0, ~0u },
    { 0x540004A0, ~0u }, { 0x60004000, ~0u }, { 0x901600C0, ~0u }, { 0x48000001, kBl }, { 0x7C982378, ~0u },
    { 0x7C771B78, ~0u }, { 0x48000001, kBl }, { 0x801A00F8, ~0u }, { 0x7CD82010, ~0u }, { 0x7C771910, ~0u },
    { 0x38A00000, ~0u }, { 0x5400F0BE, ~0u }, { 0x54C41838, ~0u }, { 0x7C190016, ~0u }, { 0x54631838, ~0u },
    { 0x50C31F7E, ~0u }, { 0x54068BFE, ~0u }, { 0x48000001, kBl }, { 0x6C608000, ~0u }, { 0x6F858000, ~0u },
    { 0x7C7B2010, ~0u }, { 0x7CA50110, ~0u }, { 0x7CA00110, ~0u }, { 0x7CA500D1, ~0u }, { 0x4082FFB8, ~0u },
    { 0x801600C0, ~0u }, { 0x3AB50001, ~0u }, { 0x2C150008, ~0u }, { 0x56940E3C, ~0u }, { 0x540004A0, ~0u },
    { 0x901600C0, ~0u }, { 0x4180FEC4, ~0u }, { 0x801600C4, ~0u }, { 0x5400045E, ~0u }, { 0x60004000, ~0u },
    { 0x901600C4, ~0u }, { 0x48000001, kBl }, { 0x7C982378, ~0u }, { 0x7C771B78, ~0u }, { 0x48000001, kBl },
    { 0x801A00F8, ~0u }, { 0x7CD82010, ~0u }, { 0x7C771910, ~0u }, { 0x38A00000, ~0u }, { 0x5400F0BE, ~0u },
    { 0x54C41838, ~0u }, { 0x7C190016, ~0u }, { 0x54631838, ~0u }, { 0x50C31F7E, ~0u }, { 0x54068BFE, ~0u },
    { 0x48000001, kBl }, { 0x6C608000, ~0u }, { 0x6F858000, ~0u }, { 0x7C7B2010, ~0u }, { 0x7CA50110, ~0u },
    { 0x7CA00110, ~0u }, { 0x7CA500D1, ~0u }, { 0x4082FFB8, ~0u }, { 0x801600C0, ~0u }, { 0x540004A0, ~0u },
    { 0x60004000, ~0u }, { 0x901600C0, ~0u }, { 0x48000001, kBl }, { 0x7C972378, ~0u }, { 0x7C781B78, ~0u },
    { 0x48000001, kBl }, { 0x801A00F8, ~0u }, { 0x7CD72010, ~0u }, { 0x7C781910, ~0u }, { 0x38A00000, ~0u },
    { 0x5400F0BE, ~0u }, { 0x54C41838, ~0u }, { 0x7C190016, ~0u }, { 0x54631838, ~0u }, { 0x50C31F7E, ~0u },
    { 0x54068BFE, ~0u }, { 0x48000001, kBl }, { 0x6C608000, ~0u }, { 0x6F858000, ~0u }, { 0x7C7B2010, ~0u },
    { 0x7CA50110, ~0u }, { 0x7CA00110, ~0u }, { 0x7CA500D1, ~0u }, { 0x4082FFB8, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x28000001, ~0u }, { 0x40820020, ~0u }, { 0x801600C8, ~0u }, { 0x54008FFF, ~0u }, { 0x41820014, ~0u },
    { 0x7FE3FB78, ~0u }, { 0x48000001, kBl }, { 0x38600000, ~0u }, { 0x480001C4, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x2C000000, ~0u }, { 0x40820018, ~0u }, { 0x801600C0, ~0u }, { 0x5400045E, ~0u }, { 0x60008000, ~0u },
    { 0x901600C0, ~0u }, { 0x48000010, ~0u }, { 0x801600C0, ~0u }, { 0x5400045E, ~0u }, { 0x901600C0, ~0u },
    { 0x801600C4, ~0u }, { 0x3BDEFFFF, ~0u }, { 0x5400045E, ~0u }, { 0x6000C000, ~0u }, { 0x901600C4, ~0u },
    { 0x801600C0, ~0u }, { 0x540004A0, ~0u }, { 0x901600C0, ~0u }, { 0x2C1E0000, ~0u }, { 0x4082FD6C, ~0u },
    { 0x3C60CD80, ~0u }, { 0x800300C4, ~0u }, { 0x5400045E, ~0u }, { 0x6000C000, ~0u }, { 0x900300C4, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x40820018, ~0u }, { 0x800300C0, ~0u }, { 0x5400045E, ~0u },
    { 0x60008000, ~0u }, { 0x900300C0, ~0u }, { 0x48000010, ~0u }, { 0x800300C0, ~0u }, { 0x5400045E, ~0u },
    { 0x900300C0, ~0u }, { 0x48000001, kBl }, { 0x3CA0431C, ~0u }, { 0x7C992378, ~0u }, { 0x7C781B78, ~0u },
    { 0x3EC08000, ~0u }, { 0x3AE5DE83, ~0u }, { 0x3AA00002, ~0u }, { 0x3A800000, ~0u }, { 0x48000001, kBl },
    { 0x801600F8, ~0u }, { 0x7CD92010, ~0u }, { 0x7C781910, ~0u }, { 0x38A00000, ~0u }, { 0x5400F0BE, ~0u },
    { 0x54C41838, ~0u }, { 0x7C170016, ~0u }, { 0x54631838, ~0u }, { 0x50C31F7E, ~0u }, { 0x54068BFE, ~0u },
    { 0x48000001, kBl }, { 0x6C608000, ~0u }, { 0x6E858000, ~0u }, { 0x7C752010, ~0u }, { 0x7CA50110, ~0u },
    { 0x7CA00110, ~0u }, { 0x7CA500D1, ~0u }, { 0x4082FFB8, ~0u }, { 0x3C60CD80, ~0u }, { 0x800300C0, ~0u },
    { 0x540004A0, ~0u }, { 0x60004000, ~0u }, { 0x900300C0, ~0u }, { 0x48000001, kBl }, { 0x3CA0431C, ~0u },
    { 0x7C992378, ~0u }, { 0x7C781B78, ~0u }, { 0x3EC08000, ~0u }, { 0x3AE5DE83, ~0u }, { 0x3AA00002, ~0u },
    { 0x3A800000, ~0u }, { 0x48000001, kBl }, { 0x801600F8, ~0u }, { 0x7CD92010, ~0u }, { 0x7C781910, ~0u },
    { 0x38A00000, ~0u }, { 0x5400F0BE, ~0u }, { 0x54C41838, ~0u }, { 0x7C170016, ~0u }, { 0x54631838, ~0u },
    { 0x50C31F7E, ~0u }, { 0x54068BFE, ~0u }, { 0x48000001, kBl }, { 0x6C608000, ~0u }, { 0x6E858000, ~0u },
    { 0x7C752010, ~0u }, { 0x7CA50110, ~0u }, { 0x7CA00110, ~0u }, { 0x7CA500D1, ~0u }, { 0x4082FFB8, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x40820018, ~0u }, { 0x3C60CD80, ~0u }, { 0x800300C0, ~0u },
    { 0x5400045E, ~0u }, { 0x900300C0, ~0u }, { 0x48000018, ~0u }, { 0x3C60CD80, ~0u }, { 0x800300C0, ~0u },
    { 0x5400045E, ~0u }, { 0x60008000, ~0u }, { 0x900300C0, ~0u }, { 0x7FE3FB78, ~0u }, { 0x48000001, kBl },
    { 0x38600001, ~0u }, { 0x39610040, ~0u }, { 0x48000001, kBl }, { 0x80010044, ~0u }, { 0x7C0803A6, ~0u },
    { 0x38210040, ~0u }, { 0x4E800020, ~0u } };
// The later Wii SDK's (Donkey Kong Country Returns, Skyward Sword, Xenoblade, Kirby's Epic Yarn,
// ...: 333 words, its waits through a helper; the same steps and the same small-data words)
const uint32_t kSendI2C1[][2] = {
    { 0x9421FFD0, ~0u }, { 0x7C0802A6, ~0u }, { 0x90010034, ~0u }, { 0x39610030, ~0u }, { 0x48000001, kBl },
    { 0x800D0000, 0xFFFF0000 }, { 0x7C7D1B78, ~0u }, { 0x7C9A2378, ~0u }, { 0x7CBB2B78, ~0u }, { 0x2C000000, ~0u },
    { 0x40820010, ~0u }, { 0x38000001, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 }, { 0x48000001, kBl },
    { 0x3C80CD80, ~0u }, { 0x7C7C1B78, ~0u }, { 0x800400C4, ~0u }, { 0x5400045E, ~0u }, { 0x6000C000, ~0u },
    { 0x900400C4, ~0u }, { 0x800400C0, ~0u }, { 0x540004A0, ~0u }, { 0x60004000, ~0u }, { 0x900400C0, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x40820014, ~0u }, { 0x800400C0, ~0u }, { 0x5400045E, ~0u },
    { 0x900400C0, ~0u }, { 0x48000014, ~0u }, { 0x800400C0, ~0u }, { 0x5400045E, ~0u }, { 0x60008000, ~0u },
    { 0x900400C0, ~0u }, { 0x48000001, kBl }, { 0x7C992378, ~0u }, { 0x7C781B78, ~0u }, { 0x3AE00002, ~0u },
    { 0x3AC00000, ~0u }, { 0x48000001, kBl }, { 0x7CF92010, ~0u }, { 0x38C001E6, ~0u }, { 0x7C181910, ~0u },
    { 0x38A00000, ~0u }, { 0x54031838, ~0u }, { 0x54E41838, ~0u }, { 0x50E31F7E, ~0u }, { 0x48000001, kBl },
    { 0x6C608000, ~0u }, { 0x6EC58000, ~0u }, { 0x7C772010, ~0u }, { 0x7CA50110, ~0u }, { 0x7CA00110, ~0u },
    { 0x7CA500D1, ~0u }, { 0x4082FFC4, ~0u }, { 0x48000001, kBl }, { 0x7C992378, ~0u }, { 0x7C781B78, ~0u },
    { 0x3AE00002, ~0u }, { 0x3AC00000, ~0u }, { 0x48000001, kBl }, { 0x7CF92010, ~0u }, { 0x38C001E6, ~0u },
    { 0x7C181910, ~0u }, { 0x38A00000, ~0u }, { 0x54031838, ~0u }, { 0x54E41838, ~0u }, { 0x50E31F7E, ~0u },
    { 0x48000001, kBl }, { 0x6C608000, ~0u }, { 0x6EC58000, ~0u }, { 0x7C772010, ~0u }, { 0x7CA50110, ~0u },
    { 0x7CA00110, ~0u }, { 0x7CA500D1, ~0u }, { 0x4082FFC4, ~0u }, { 0x7FA3EB78, ~0u }, { 0x48000001, kBl },
    { 0x2C030000, ~0u }, { 0x40820014, ~0u }, { 0x7F83E378, ~0u }, { 0x48000001, kBl }, { 0x38600000, ~0u },
    { 0x480003C8, ~0u }, { 0x3FE0CD80, ~0u }, { 0x3B000002, ~0u }, { 0x801F00C4, ~0u }, { 0x3B200000, ~0u },
    { 0x5400045E, ~0u }, { 0x6000C000, ~0u }, { 0x901F00C4, ~0u }, { 0x48000264, ~0u }, { 0x8BBA0000, ~0u },
    { 0x3BC00000, ~0u }, { 0x3B5A0001, ~0u }, { 0x57A00631, ~0u }, { 0x41820034, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x2C000000, ~0u }, { 0x40820014, ~0u }, { 0x801F00C0, ~0u }, { 0x5400045E, ~0u }, { 0x901F00C0, ~0u },
    { 0x48000044, ~0u }, { 0x801F00C0, ~0u }, { 0x5400045E, ~0u }, { 0x60008000, ~0u }, { 0x901F00C0, ~0u },
    { 0x48000030, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x40820018, ~0u }, { 0x801F00C0, ~0u },
    { 0x5400045E, ~0u }, { 0x60008000, ~0u }, { 0x901F00C0, ~0u }, { 0x48000010, ~0u }, { 0x801F00C0, ~0u },
    { 0x5400045E, ~0u }, { 0x901F00C0, ~0u }, { 0x48000001, kBl }, { 0x7C972378, ~0u }, { 0x7C761B78, ~0u },
    { 0x48000001, kBl }, { 0x7CF72010, ~0u }, { 0x38C001E6, ~0u }, { 0x7C161910, ~0u }, { 0x38A00000, ~0u },
    { 0x54031838, ~0u }, { 0x54E41838, ~0u }, { 0x50E31F7E, ~0u }, { 0x48000001, kBl }, { 0x6C608000, ~0u },
    { 0x6F258000, ~0u }, { 0x7C782010, ~0u }, { 0x7CA50110, ~0u }, { 0x7CA00110, ~0u }, { 0x7CA500D1, ~0u },
    { 0x4082FFC4, ~0u }, { 0x801F00C0, ~0u }, { 0x540004A0, ~0u }, { 0x60004000, ~0u }, { 0x901F00C0, ~0u },
    { 0x48000001, kBl }, { 0x7C962378, ~0u }, { 0x7C771B78, ~0u }, { 0x48000001, kBl }, { 0x7CF62010, ~0u },
    { 0x38C001E6, ~0u }, { 0x7C171910, ~0u }, { 0x38A00000, ~0u }, { 0x54031838, ~0u }, { 0x54E41838, ~0u },
    { 0x50E31F7E, ~0u }, { 0x48000001, kBl }, { 0x6C608000, ~0u }, { 0x6F258000, ~0u }, { 0x7C782010, ~0u },
    { 0x7CA50110, ~0u }, { 0x7CA00110, ~0u }, { 0x7CA500D1, ~0u }, { 0x4082FFC4, ~0u }, { 0x801F00C0, ~0u },
    { 0x3BDE0001, ~0u }, { 0x2C1E0008, ~0u }, { 0x57BD0E3C, ~0u }, { 0x540004A0, ~0u }, { 0x901F00C0, ~0u },
    { 0x4180FEDC, ~0u }, { 0x801F00C4, ~0u }, { 0x5400045E, ~0u }, { 0x60004000, ~0u }, { 0x901F00C4, ~0u },
    { 0x48000001, kBl }, { 0x7C9E2378, ~0u }, { 0x7C7D1B78, ~0u }, { 0x48000001, kBl }, { 0x7CFE2010, ~0u },
    { 0x38C001E6, ~0u }, { 0x7C1D1910, ~0u }, { 0x38A00000, ~0u }, { 0x54031838, ~0u }, { 0x54E41838, ~0u },
    { 0x50E31F7E, ~0u }, { 0x48000001, kBl }, { 0x6C608000, ~0u }, { 0x6F258000, ~0u }, { 0x7C782010, ~0u },
    { 0x7CA50110, ~0u }, { 0x7CA00110, ~0u }, { 0x7CA500D1, ~0u }, { 0x4082FFC4, ~0u }, { 0x801F00C0, ~0u },
    { 0x540004A0, ~0u }, { 0x60004000, ~0u }, { 0x901F00C0, ~0u }, { 0x48000001, kBl }, { 0x7C9E2378, ~0u },
    { 0x7C7D1B78, ~0u }, { 0x48000001, kBl }, { 0x7CFE2010, ~0u }, { 0x38C001E6, ~0u }, { 0x7C1D1910, ~0u },
    { 0x38A00000, ~0u }, { 0x54031838, ~0u }, { 0x54E41838, ~0u }, { 0x50E31F7E, ~0u }, { 0x48000001, kBl },
    { 0x6C608000, ~0u }, { 0x6F258000, ~0u }, { 0x7C782010, ~0u }, { 0x7CA50110, ~0u }, { 0x7CA00110, ~0u },
    { 0x7CA500D1, ~0u }, { 0x4082FFC4, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000001, ~0u }, { 0x40820020, ~0u },
    { 0x801F00C8, ~0u }, { 0x54008FFF, ~0u }, { 0x41820014, ~0u }, { 0x7F83E378, ~0u }, { 0x48000001, kBl },
    { 0x38600000, ~0u }, { 0x48000194, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x40820018, ~0u },
    { 0x801F00C0, ~0u }, { 0x5400045E, ~0u }, { 0x60008000, ~0u }, { 0x901F00C0, ~0u }, { 0x48000010, ~0u },
    { 0x801F00C0, ~0u }, { 0x5400045E, ~0u }, { 0x901F00C0, ~0u }, { 0x801F00C4, ~0u }, { 0x3B7BFFFF, ~0u },
    { 0x5400045E, ~0u }, { 0x6000C000, ~0u }, { 0x901F00C4, ~0u }, { 0x801F00C0, ~0u }, { 0x540004A0, ~0u },
    { 0x901F00C0, ~0u }, { 0x2C1B0000, ~0u }, { 0x4082FD9C, ~0u }, { 0x3C60CD80, ~0u }, { 0x800300C4, ~0u },
    { 0x5400045E, ~0u }, { 0x6000C000, ~0u }, { 0x900300C4, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u },
    { 0x40820018, ~0u }, { 0x800300C0, ~0u }, { 0x5400045E, ~0u }, { 0x60008000, ~0u }, { 0x900300C0, ~0u },
    { 0x48000010, ~0u }, { 0x800300C0, ~0u }, { 0x5400045E, ~0u }, { 0x900300C0, ~0u }, { 0x48000001, kBl },
    { 0x7C9E2378, ~0u }, { 0x7C7D1B78, ~0u }, { 0x3B600002, ~0u }, { 0x3B400000, ~0u }, { 0x48000001, kBl },
    { 0x7CFE2010, ~0u }, { 0x38C001E6, ~0u }, { 0x7C1D1910, ~0u }, { 0x38A00000, ~0u }, { 0x54031838, ~0u },
    { 0x54E41838, ~0u }, { 0x50E31F7E, ~0u }, { 0x48000001, kBl }, { 0x6C608000, ~0u }, { 0x6F458000, ~0u },
    { 0x7C7B2010, ~0u }, { 0x7CA50110, ~0u }, { 0x7CA00110, ~0u }, { 0x7CA500D1, ~0u }, { 0x4082FFC4, ~0u },
    { 0x3C60CD80, ~0u }, { 0x800300C0, ~0u }, { 0x540004A0, ~0u }, { 0x60004000, ~0u }, { 0x900300C0, ~0u },
    { 0x48000001, kBl }, { 0x7C9E2378, ~0u }, { 0x7C7D1B78, ~0u }, { 0x3B600002, ~0u }, { 0x3B400000, ~0u },
    { 0x48000001, kBl }, { 0x7CFE2010, ~0u }, { 0x38C001E6, ~0u }, { 0x7C1D1910, ~0u }, { 0x38A00000, ~0u },
    { 0x54031838, ~0u }, { 0x54E41838, ~0u }, { 0x50E31F7E, ~0u }, { 0x48000001, kBl }, { 0x6C608000, ~0u },
    { 0x6F458000, ~0u }, { 0x7C7B2010, ~0u }, { 0x7CA50110, ~0u }, { 0x7CA00110, ~0u }, { 0x7CA500D1, ~0u },
    { 0x4082FFC4, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x40820018, ~0u }, { 0x3C60CD80, ~0u },
    { 0x800300C0, ~0u }, { 0x5400045E, ~0u }, { 0x900300C0, ~0u }, { 0x48000018, ~0u }, { 0x3C60CD80, ~0u },
    { 0x800300C0, ~0u }, { 0x5400045E, ~0u }, { 0x60008000, ~0u }, { 0x900300C0, ~0u }, { 0x7F83E378, ~0u },
    { 0x48000001, kBl }, { 0x38600001, ~0u }, { 0x39610030, ~0u }, { 0x48000001, kBl }, { 0x80010034, ~0u },
    { 0x7C0803A6, ~0u }, { 0x38210030, ~0u }, { 0x4E800020, ~0u } };
}

PPC_OVERRIDE(__VISendI2CData)
{
    static int state = -1;
    static uint32_t senseVar = 0, initVar = 0;
    PROGRAM_STATICS(state, senseVar, initVar);   // (game_addrs.h: checked again in another program)
    if (state < 0)
    {
        const uint32_t f = GameAddr(GA::__VISendI2CData);
        state = f && !NoNative() &&
                (Matches(f, kSendI2C, std::size(kSendI2C)) || Matches(f, kSendI2C1, std::size(kSendI2C1)));
        if (state)
        {
            initVar = Sda(ctx, f, 5);
            senseVar = Sda(ctx, f, 12);
        }
        LOG_INFO("native VI: __VISendI2CData {}", state ? "natively" : "stays the game's");
    }
    if (state && !Read32(initVar))   // (the first transfer: the library's I2C state set up)
    {
        Write32(senseVar, 1);
        Write32(initVar, 1);
    }
    const uint32_t sense = state ? Read32(senseVar) : 0;
    if (!state || (sense == 1 && (HLW_Read32(0xC8) & 0x8000)))   // (no acknowledge would come)
    {
        PPC_ORIGINAL(__VISendI2CData);
        return;
    }
    HLW_Write32(0xC4, HLW_Read32(0xC4) | 0xC000);   // (both lines driven)
    HLW_Write32(0xC0, (HLW_Read32(0xC0) & ~0xC000u) | 0x4000 | (sense ? 0x8000 : 0));   // (the stop condition's end)
    ctx.r[3] = 1;
}

// Another program in main.dol's place (game_addrs.h): its VIGetCurrentLine is checked again
ON_PROGRAM_SWITCH(NativeViProgramSwitched)
{
    s_currentLine = -1;
    s_currTiming = 0;
}

// Another program in main.dol's place (game_addrs.h): its retrace handler are checked again there, not
// called at the old program's addresses
ON_PROGRAM_SWITCH(NativeViRetraceProgramSwitched)
{
    s_rt = decltype(s_rt){};
    s_wii = decltype(s_wii){};
    s_wiiEarly = decltype(s_wiiEarly){};
}
