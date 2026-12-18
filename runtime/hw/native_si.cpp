// SPDX-License-Identifier: GPL-2.0-or-later
// (the native layer's state about the game's code is kept per program: game_addrs.h)
#define PPC_OVERRIDE_MODE PER_PROGRAM
// The controllers layer's serial interface, natively (docs/fully-native.md: the controllers / SI
// layer).
//
// The SDK's SI library (SIBios.c) talks to the controller ports through the serial interface
// (0xCC006400): __SITransfer starts a command on a channel (the bytes through the I/O buffer at
// 0x80, the lengths and channel in the communication status register 0x34), and
// SIInterruptHandler takes the interrupts: a transfer complete (its CompleteTransfer copies the
// answer out of the I/O buffer, notes the error and the time; the next queued packet is started;
// the transfer's callback called; a port whose type is still "busy" asked again) and the
// controllers' polled input ready (SIGetResponseRaw takes each channel's two input words; once
// every polled channel has answered recently, the RDST handlers run: PAD's sampling). Games that
// probe their empty ports (Pokemon XD) made thousands of these register accesses a second.
//
// Natively the same steps run here against the runtime's SI (SI_Read32 / SI_Write32), with the
// library's own variables (Si: +68 the channel, +72 the poll register, +76/+80 the input length and
// buffer, +84 the callback, +88 the four types; the packets block: four 32-byte packets, their
// alarms at +128, the RDST handlers at +416, the input's VI lines at +480; the transfer and type
// times; the input buffers) and the game's own OS calls, VIGetCurrentLine, SITransfer and
// callbacks. The GameCube builds are taken, checked word for word (SIInterruptHandler and its
// CompleteTransfer, __SITransfer: 16 games of 2003-2005 and 6 of 2001-2002, whose Si block starts
// 68 bytes later; SIGetResponseRaw: 21), and the Wii SDK's SIInterruptHandler, CompleteTransfer and
// __SITransfer (two builds, 17 programs: native_si_wii.inc; SIGetResponseRaw's work done inside the
// handler, the packets block laid out otherwise); any other runs the game's. RECOMP_NO_NATIVE_SI:
// the game's own (a test aid).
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
// the library's blocks' addresses (lis/addi) and the small-data offsets (r13)
const uint32_t kSiIrq[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3CA0CC00, ~0u }, { 0x90010004, ~0u }, { 0x3CE00000, 0xFFFF0000 }, { 0x3CC00000, 0xFFFF0000 },
    { 0x9421FFB8, ~0u }, { 0xBEA1001C, ~0u }, { 0x3BC30000, ~0u }, { 0x3BE40000, ~0u }, { 0x3B870000, 0xFFFF0000 },
    { 0x3BA60000, 0xFFFF0000 }, { 0x83056434, ~0u }, { 0x57050002, ~0u }, { 0x3C054000, ~0u }, { 0x28000000, ~0u },
    { 0x40820184, ~0u }, { 0x82FD0044, ~0u }, { 0x48000001, kBl }, { 0x82BD0054, ~0u }, { 0x3B600000, ~0u },
    { 0x3AC30000, ~0u }, { 0x937D0054, ~0u }, { 0x3B570000, ~0u }, { 0x3B5A0001, ~0u }, { 0x7F401670, ~0u },
    { 0x7C000194, ~0u }, { 0x5400103A, ~0u }, { 0x7C00D010, ~0u }, { 0x7C1A0378, ~0u }, { 0x54002834, ~0u },
    { 0x7F3C0214, ~0u }, { 0x80190000, ~0u }, { 0x2C00FFFF, ~0u }, { 0x4182006C, ~0u }, { 0x48000001, kBl },
    { 0x80190018, ~0u }, { 0x6C658000, ~0u }, { 0x80D9001C, ~0u }, { 0x6C038000, ~0u }, { 0x7C062010, ~0u },
    { 0x7C632910, ~0u }, { 0x7C652910, ~0u }, { 0x7C6300D1, ~0u }, { 0x40820044, ~0u }, { 0x80790000, ~0u },
    { 0x80990004, ~0u }, { 0x80B90008, ~0u }, { 0x80D9000C, ~0u }, { 0x80F90010, ~0u }, { 0x81190014, ~0u },
    { 0x48000001, kBl }, { 0x2C030000, ~0u }, { 0x4182002C, ~0u }, { 0x1C1A0028, ~0u }, { 0x7C7C0214, ~0u },
    { 0x38630080, ~0u }, { 0x48000001, kBl }, { 0x3800FFFF, ~0u }, { 0x90190000, ~0u }, { 0x48000010, ~0u },
    { 0x3B7B0001, ~0u }, { 0x2C1B0004, ~0u }, { 0x4180FF64, ~0u }, { 0x28150000, ~0u }, { 0x4182001C, ~0u },
    { 0x39950000, ~0u }, { 0x7D8803A6, ~0u }, { 0x38770000, ~0u }, { 0x38960000, ~0u }, { 0x38BF0000, ~0u },
    { 0x4E800021, ~0u }, { 0x3C60CC00, ~0u }, { 0x38836400, ~0u }, { 0x80A36438, ~0u }, { 0x56E01838, ~0u },
    { 0x3C600F00, ~0u }, { 0x7C600630, ~0u }, { 0x7CA50038, ~0u }, { 0x56E0103A, ~0u }, { 0x90A40038, ~0u },
    { 0x7CDD0214, ~0u }, { 0x84060058, ~0u }, { 0x28000080, ~0u }, { 0x40820074, ~0u }, { 0x56E02834, ~0u },
    { 0x7C1C002E, ~0u }, { 0x38600001, ~0u }, { 0x2C00FFFF, ~0u }, { 0x40820014, ~0u }, { 0x801D0044, ~0u },
    { 0x7C00B800, ~0u }, { 0x41820008, ~0u }, { 0x38600000, ~0u }, { 0x2C030000, ~0u }, { 0x40820048, ~0u },
    { 0x3C608000, ~0u }, { 0x800300F8, ~0u }, { 0x3C60431C, ~0u }, { 0x3C800000, 0xFFFF0000 }, { 0x5400F0BE, ~0u },
    { 0x3863DE83, ~0u }, { 0x7C030016, ~0u }, { 0x54008BFE, ~0u }, { 0x1C000041, ~0u }, { 0x39040000, 0xFFFF0000 },
    { 0x540AE8FE, ~0u }, { 0x38770000, ~0u }, { 0x388D0000, 0xFFFF0000 }, { 0x38A00001, ~0u }, { 0x38E00003, ~0u },
    { 0x39200000, ~0u }, { 0x48000001, kBl }, { 0x570300C8, ~0u }, { 0x3C03E800, ~0u }, { 0x28000000, ~0u },
    { 0x40820164, ~0u }, { 0x48000001, kBl }, { 0x801D0048, ~0u }, { 0x3AFC01E0, ~0u }, { 0x3B1D0048, ~0u },
    { 0x3AD70000, ~0u }, { 0x3AA30001, ~0u }, { 0x541A85BE, ~0u }, { 0x3B200000, ~0u }, { 0x7F23CB78, ~0u },
    { 0x48000001, kBl }, { 0x2C030000, ~0u }, { 0x41820008, ~0u }, { 0x92B60000, ~0u }, { 0x3B390001, ~0u },
    { 0x2C190004, ~0u }, { 0x3AD60004, ~0u }, { 0x4180FFE0, ~0u }, { 0x80B80000, ~0u }, { 0x3C608000, ~0u },
    { 0x38000018, ~0u }, { 0x7C600430, ~0u }, { 0x7CA00039, ~0u }, { 0x5746F87E, ~0u }, { 0x41820024, ~0u },
    { 0x80170000, ~0u }, { 0x28000000, ~0u }, { 0x418200F8, ~0u }, { 0x80170000, ~0u }, { 0x7C060214, ~0u },
    { 0x7C00A840, ~0u }, { 0x40800008, ~0u }, { 0x480000E4, ~0u }, { 0x38000019, ~0u }, { 0x7C600430, ~0u },
    { 0x7CA00039, ~0u }, { 0x38970004, ~0u }, { 0x41820024, ~0u }, { 0x80040000, ~0u }, { 0x28000000, ~0u },
    { 0x418200C4, ~0u }, { 0x80040000, ~0u }, { 0x7C060214, ~0u }, { 0x7C00A840, ~0u }, { 0x40800008, ~0u },
    { 0x480000B0, ~0u }, { 0x3800001A, ~0u }, { 0x7C600430, ~0u }, { 0x7CA00039, ~0u }, { 0x38840004, ~0u },
    { 0x41820024, ~0u }, { 0x80040000, ~0u }, { 0x28000000, ~0u }, { 0x41820090, ~0u }, { 0x80040000, ~0u },
    { 0x7C060214, ~0u }, { 0x7C00A840, ~0u }, { 0x40800008, ~0u }, { 0x4800007C, ~0u }, { 0x3800001B, ~0u },
    { 0x7C600430, ~0u }, { 0x7CA00039, ~0u }, { 0x38840004, ~0u }, { 0x41820024, ~0u }, { 0x80040000, ~0u },
    { 0x28000000, ~0u }, { 0x4182005C, ~0u }, { 0x80040000, ~0u }, { 0x7C060214, ~0u }, { 0x7C00A840, ~0u },
    { 0x40800008, ~0u }, { 0x48000048, ~0u }, { 0x3AC00000, ~0u }, { 0x92D70000, ~0u }, { 0x3ABC01A0, ~0u },
    { 0x92DC01E4, ~0u }, { 0x92DC01E8, ~0u }, { 0x92DC01EC, ~0u }, { 0x81950000, ~0u }, { 0x280C0000, ~0u },
    { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x387E0000, ~0u }, { 0x389F0000, ~0u }, { 0x4E800021, ~0u },
    { 0x3AD60001, ~0u }, { 0x2C160004, ~0u }, { 0x3AB50004, ~0u }, { 0x4180FFD8, ~0u }, { 0xBAA1001C, ~0u },
    { 0x8001004C, ~0u }, { 0x38210048, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kSiComplete[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3C60CC00, ~0u }, { 0x90010004, ~0u }, { 0x9421FFE0, ~0u }, { 0x93E1001C, ~0u },
    { 0x93C10018, ~0u }, { 0x3BC36400, ~0u }, { 0x93A10014, ~0u }, { 0x3BBE0034, ~0u }, { 0x93810010, ~0u },
    { 0x80036434, ~0u }, { 0x83836438, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x64008000, ~0u }, { 0x5400003C, ~0u },
    { 0x901E0034, ~0u }, { 0x3BE30000, 0xFFFF0000 }, { 0x801F0044, ~0u }, { 0x2C00FFFF, ~0u }, { 0x41820274, ~0u },
    { 0x48000001, kBl }, { 0x80DF0044, ~0u }, { 0x3CA00000, 0xFFFF0000 }, { 0x38050000, 0xFFFF0000 }, { 0x54C51838, ~0u },
    { 0x7CA02A14, ~0u }, { 0x90850004, ~0u }, { 0x38DF004C, ~0u }, { 0x38800000, ~0u }, { 0x90650000, ~0u },
    { 0x801F004C, ~0u }, { 0x80BF0050, ~0u }, { 0x5407F0BE, ~0u }, { 0x28070000, ~0u }, { 0x408100A0, ~0u },
    { 0x28070008, ~0u }, { 0x3867FFF8, ~0u }, { 0x40810234, ~0u }, { 0x38030007, ~0u }, { 0x5400E8FE, ~0u },
    { 0x28030000, ~0u }, { 0x7C0903A6, ~0u }, { 0x40810220, ~0u }, { 0x801E0080, ~0u }, { 0x38840008, ~0u },
    { 0x90050000, ~0u }, { 0x801E0084, ~0u }, { 0x90050004, ~0u }, { 0x801E0088, ~0u }, { 0x90050008, ~0u },
    { 0x801E008C, ~0u }, { 0x9005000C, ~0u }, { 0x801E0090, ~0u }, { 0x90050010, ~0u }, { 0x801E0094, ~0u },
    { 0x90050014, ~0u }, { 0x801E0098, ~0u }, { 0x90050018, ~0u }, { 0x801E009C, ~0u }, { 0x3BDE0020, ~0u },
    { 0x9005001C, ~0u }, { 0x38A50020, ~0u }, { 0x4200FFB4, ~0u }, { 0x480001CC, ~0u }, { 0x7C043850, ~0u },
    { 0x7C043840, ~0u }, { 0x7C0903A6, ~0u }, { 0x4080001C, ~0u }, { 0x80030080, ~0u }, { 0x38630004, ~0u },
    { 0x38840001, ~0u }, { 0x90050000, ~0u }, { 0x38A50004, ~0u }, { 0x4200FFEC, ~0u }, { 0x80060000, ~0u },
    { 0x540307BF, ~0u }, { 0x41820110, ~0u }, { 0x3CC0CC00, ~0u }, { 0x38C66400, ~0u }, { 0x5480103A, ~0u },
    { 0x7C860214, ~0u }, { 0x80C40080, ~0u }, { 0x38800000, ~0u }, { 0x408100F4, ~0u }, { 0x28030008, ~0u },
    { 0x38E3FFF8, ~0u }, { 0x408100BC, ~0u }, { 0x38070007, ~0u }, { 0x5400E8FE, ~0u }, { 0x28070000, ~0u },
    { 0x7C0903A6, ~0u }, { 0x408100A8, ~0u }, { 0x20040003, ~0u }, { 0x54071838, ~0u }, { 0x38040001, ~0u },
    { 0x7CC73C30, ~0u }, { 0x20000003, ~0u }, { 0x98E50000, ~0u }, { 0x54001838, ~0u }, { 0x38E40002, ~0u },
    { 0x7CC00430, ~0u }, { 0x20E70003, ~0u }, { 0x98050001, ~0u }, { 0x54E71838, ~0u }, { 0x7CCC3C30, ~0u },
    { 0x7CE400D0, ~0u }, { 0x99850002, ~0u }, { 0x54E81838, ~0u }, { 0x38E40004, ~0u }, { 0x7CCB4430, ~0u },
    { 0x20E70003, ~0u }, { 0x99650003, ~0u }, { 0x54E81838, ~0u }, { 0x38E40005, ~0u }, { 0x7CCA4430, ~0u },
    { 0x20E70003, ~0u }, { 0x99450004, ~0u }, { 0x54E81838, ~0u }, { 0x7CC94430, ~0u }, { 0x38E40006, ~0u },
    { 0x99250005, ~0u }, { 0x21070003, ~0u }, { 0x38E40007, ~0u }, { 0x55081838, ~0u }, { 0x7CC84430, ~0u },
    { 0x20E70003, ~0u }, { 0x99050006, ~0u }, { 0x54E71838, ~0u }, { 0x7CC73C30, ~0u }, { 0x98E50007, ~0u },
    { 0x38A50008, ~0u }, { 0x38840008, ~0u }, { 0x4200FF60, ~0u }, { 0x7C041850, ~0u }, { 0x7C041840, ~0u },
    { 0x7C0903A6, ~0u }, { 0x40800020, ~0u }, { 0x20040003, ~0u }, { 0x54001838, ~0u }, { 0x7CC00430, ~0u },
    { 0x98050000, ~0u }, { 0x38A50001, ~0u }, { 0x38840001, ~0u }, { 0x4200FFE8, ~0u }, { 0x801D0000, ~0u },
    { 0x54000085, ~0u }, { 0x4182004C, ~0u }, { 0x807F0044, ~0u }, { 0x20030003, ~0u }, { 0x54001838, ~0u },
    { 0x7F9C0430, ~0u }, { 0x579C073E, ~0u }, { 0x57800739, ~0u }, { 0x41820020, ~0u }, { 0x5460103A, ~0u },
    { 0x7C7F0214, ~0u }, { 0x84030058, ~0u }, { 0x54000631, ~0u }, { 0x4082000C, ~0u }, { 0x38000008, ~0u },
    { 0x90030000, ~0u }, { 0x281C0000, ~0u }, { 0x40820030, ~0u }, { 0x3B800004, ~0u }, { 0x48000028, ~0u },
    { 0x48000001, kBl }, { 0x80DF0044, ~0u }, { 0x3CA00000, 0xFFFF0000 }, { 0x38050000, 0xFFFF0000 }, { 0x54C51838, ~0u },
    { 0x7CA02A14, ~0u }, { 0x90850004, ~0u }, { 0x3B800000, ~0u }, { 0x90650000, ~0u }, { 0x3800FFFF, ~0u },
    { 0x901F0044, ~0u }, { 0x7F83E378, ~0u }, { 0x48000018, ~0u }, { 0x3C60CC00, ~0u }, { 0x5480103A, ~0u },
    { 0x38636400, ~0u }, { 0x7C630214, ~0u }, { 0x4BFFFE28, ~0u }, { 0x80010024, ~0u }, { 0x83E1001C, ~0u },
    { 0x83C10018, ~0u }, { 0x83A10014, ~0u }, { 0x83810010, ~0u }, { 0x38210020, ~0u }, { 0x7C0803A6, ~0u },
    { 0x4E800020, ~0u } };
const uint32_t kSiTransfer[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3D200000, 0xFFFF0000 }, { 0x90010004, ~0u }, { 0x9421FFB8, ~0u }, { 0xBF21002C, ~0u },
    { 0x3B430000, ~0u }, { 0x3B640000, ~0u }, { 0x3B850000, ~0u }, { 0x3BA60000, ~0u }, { 0x3BC70000, ~0u },
    { 0x3BE80000, ~0u }, { 0x3B290000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x80190044, ~0u }, { 0x2C00FFFF, ~0u },
    { 0x41820010, ~0u }, { 0x48000001, kBl }, { 0x38600000, ~0u }, { 0x480001B0, ~0u }, { 0x3CC0CC00, ~0u },
    { 0x57401838, ~0u }, { 0x80E66438, ~0u }, { 0x3C800F00, ~0u }, { 0x7C800630, ~0u }, { 0x7CE70038, ~0u },
    { 0x90E66438, ~0u }, { 0x381C0003, ~0u }, { 0x5404F0BE, ~0u }, { 0x93590044, ~0u }, { 0x28040000, ~0u },
    { 0x38A00000, ~0u }, { 0x93F90054, ~0u }, { 0x93D9004C, ~0u }, { 0x93B90050, ~0u }, { 0x408100A4, ~0u },
    { 0x28040008, ~0u }, { 0x38E4FFF8, ~0u }, { 0x4081014C, ~0u }, { 0x38070007, ~0u }, { 0x5400E8FE, ~0u },
    { 0x28070000, ~0u }, { 0x7C0903A6, ~0u }, { 0x38FB0000, ~0u }, { 0x38C66400, ~0u }, { 0x40810130, ~0u },
    { 0x80070000, ~0u }, { 0x38A50008, ~0u }, { 0x90060080, ~0u }, { 0x80070004, ~0u }, { 0x90060084, ~0u },
    { 0x80070008, ~0u }, { 0x90060088, ~0u }, { 0x8007000C, ~0u }, { 0x9006008C, ~0u }, { 0x80070010, ~0u },
    { 0x90060090, ~0u }, { 0x80070014, ~0u }, { 0x90060094, ~0u }, { 0x80070018, ~0u }, { 0x90060098, ~0u },
    { 0x8007001C, ~0u }, { 0x38E70020, ~0u }, { 0x9006009C, ~0u }, { 0x38C60020, ~0u }, { 0x4200FFB4, ~0u },
    { 0x480000DC, ~0u }, { 0x7C052050, ~0u }, { 0x7C052040, ~0u }, { 0x7C0903A6, ~0u }, { 0x40800018, ~0u },
    { 0x80060000, ~0u }, { 0x38C60004, ~0u }, { 0x90070080, ~0u }, { 0x38E70004, ~0u }, { 0x4200FFF0, ~0u },
    { 0x3C80CC00, ~0u }, { 0x38C46400, ~0u }, { 0x84060034, ~0u }, { 0x38800001, ~0u }, { 0x90010024, ~0u },
    { 0x281F0000, ~0u }, { 0x88010024, ~0u }, { 0x50803E30, ~0u }, { 0x98010024, ~0u }, { 0x41820008, ~0u },
    { 0x48000008, ~0u }, { 0x38800000, ~0u }, { 0x88010024, ~0u }, { 0x50803672, ~0u }, { 0x281C0080, ~0u },
    { 0x98010024, ~0u }, { 0x4082000C, ~0u }, { 0x38000000, ~0u }, { 0x48000008, ~0u }, { 0x7F80E378, ~0u },
    { 0x5404063E, ~0u }, { 0x88010025, ~0u }, { 0x5080067E, ~0u }, { 0x281E0080, ~0u }, { 0x98010025, ~0u },
    { 0x4082000C, ~0u }, { 0x38000000, ~0u }, { 0x48000008, ~0u }, { 0x7FC0F378, ~0u }, { 0x5404063E, ~0u },
    { 0x88010026, ~0u }, { 0x5080067E, ~0u }, { 0x98010026, ~0u }, { 0x38800001, ~0u }, { 0x88010027, ~0u },
    { 0x53400F7C, ~0u }, { 0x98010027, ~0u }, { 0x88010027, ~0u }, { 0x508007FE, ~0u }, { 0x98010027, ~0u },
    { 0x80010024, ~0u }, { 0x90060000, ~0u }, { 0x48000001, kBl }, { 0x38600001, ~0u }, { 0x4800001C, ~0u },
    { 0x3CC0CC00, ~0u }, { 0x54A0103A, ~0u }, { 0x38E66400, ~0u }, { 0x7CDB0214, ~0u }, { 0x7CE70214, ~0u },
    { 0x4BFFFF14, ~0u }, { 0xBB21002C, ~0u }, { 0x8001004C, ~0u }, { 0x38210048, ~0u }, { 0x7C0803A6, ~0u },
    { 0x4E800020, ~0u } };
// The 2001-2002 builds (Melee, Sunshine, Star Fox Adventures, Animal Crossing, Clone Wars,
// 4x4 Evolution 2): the same code, but the library's Si block starts at its channel field (+68 in
// the later builds' block), so every Si field is 68 lower in their loads and stores
const uint32_t kSiIrq2[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3CA0CC00, ~0u }, { 0x90010004, ~0u }, { 0x3CE00000, 0xFFFF0000 }, { 0x3CC00000, 0xFFFF0000 },
    { 0x9421FFB8, ~0u }, { 0xBEA1001C, ~0u }, { 0x3BC30000, ~0u }, { 0x3BE40000, ~0u }, { 0x3B870000, 0xFFFF0000 },
    { 0x3BA60000, 0xFFFF0000 }, { 0x83056434, ~0u }, { 0x57050002, ~0u }, { 0x3C054000, ~0u }, { 0x28000000, ~0u },
    { 0x40820184, ~0u }, { 0x82FD0000, ~0u }, { 0x48000001, kBl }, { 0x82BD0010, ~0u }, { 0x3B600000, ~0u },
    { 0x3AC30000, ~0u }, { 0x937D0010, ~0u }, { 0x3B570000, ~0u }, { 0x3B5A0001, ~0u }, { 0x7F401670, ~0u },
    { 0x7C000194, ~0u }, { 0x5400103A, ~0u }, { 0x7C00D010, ~0u }, { 0x7C1A0378, ~0u }, { 0x54002834, ~0u },
    { 0x7F3C0214, ~0u }, { 0x80190000, ~0u }, { 0x2C00FFFF, ~0u }, { 0x4182006C, ~0u }, { 0x48000001, kBl },
    { 0x80190018, ~0u }, { 0x6C658000, ~0u }, { 0x80D9001C, ~0u }, { 0x6C038000, ~0u }, { 0x7C062010, ~0u },
    { 0x7C632910, ~0u }, { 0x7C652910, ~0u }, { 0x7C6300D1, ~0u }, { 0x40820044, ~0u }, { 0x80790000, ~0u },
    { 0x80990004, ~0u }, { 0x80B90008, ~0u }, { 0x80D9000C, ~0u }, { 0x80F90010, ~0u }, { 0x81190014, ~0u },
    { 0x48000001, kBl }, { 0x2C030000, ~0u }, { 0x4182002C, ~0u }, { 0x1C1A0028, ~0u }, { 0x7C7C0214, ~0u },
    { 0x38630080, ~0u }, { 0x48000001, kBl }, { 0x3800FFFF, ~0u }, { 0x90190000, ~0u }, { 0x48000010, ~0u },
    { 0x3B7B0001, ~0u }, { 0x2C1B0004, ~0u }, { 0x4180FF64, ~0u }, { 0x28150000, ~0u }, { 0x4182001C, ~0u },
    { 0x39950000, ~0u }, { 0x7D8803A6, ~0u }, { 0x38770000, ~0u }, { 0x38960000, ~0u }, { 0x38BF0000, ~0u },
    { 0x4E800021, ~0u }, { 0x3C60CC00, ~0u }, { 0x38836400, ~0u }, { 0x80A36438, ~0u }, { 0x56E01838, ~0u },
    { 0x3C600F00, ~0u }, { 0x7C600630, ~0u }, { 0x7CA50038, ~0u }, { 0x56E0103A, ~0u }, { 0x90A40038, ~0u },
    { 0x7CDD0214, ~0u }, { 0x84060014, ~0u }, { 0x28000080, ~0u }, { 0x40820074, ~0u }, { 0x56E02834, ~0u },
    { 0x7C1C002E, ~0u }, { 0x38600001, ~0u }, { 0x2C00FFFF, ~0u }, { 0x40820014, ~0u }, { 0x801D0000, ~0u },
    { 0x7C00B800, ~0u }, { 0x41820008, ~0u }, { 0x38600000, ~0u }, { 0x2C030000, ~0u }, { 0x40820048, ~0u },
    { 0x3C608000, ~0u }, { 0x800300F8, ~0u }, { 0x3C60431C, ~0u }, { 0x3C800000, 0xFFFF0000 }, { 0x5400F0BE, ~0u },
    { 0x3863DE83, ~0u }, { 0x7C030016, ~0u }, { 0x54008BFE, ~0u }, { 0x1C000041, ~0u }, { 0x39040000, 0xFFFF0000 },
    { 0x540AE8FE, ~0u }, { 0x38770000, ~0u }, { 0x388D0000, 0xFFFF0000 }, { 0x38A00001, ~0u }, { 0x38E00003, ~0u },
    { 0x39200000, ~0u }, { 0x48000001, kBl }, { 0x570300C8, ~0u }, { 0x3C03E800, ~0u }, { 0x28000000, ~0u },
    { 0x40820164, ~0u }, { 0x48000001, kBl }, { 0x801D0004, ~0u }, { 0x3AFC01E0, ~0u }, { 0x3B1D0004, ~0u },
    { 0x3AD70000, ~0u }, { 0x3AA30001, ~0u }, { 0x541A85BE, ~0u }, { 0x3B200000, ~0u }, { 0x7F23CB78, ~0u },
    { 0x48000001, kBl }, { 0x2C030000, ~0u }, { 0x41820008, ~0u }, { 0x92B60000, ~0u }, { 0x3B390001, ~0u },
    { 0x2C190004, ~0u }, { 0x3AD60004, ~0u }, { 0x4180FFE0, ~0u }, { 0x80B80000, ~0u }, { 0x3C608000, ~0u },
    { 0x38000018, ~0u }, { 0x7C600430, ~0u }, { 0x7CA00039, ~0u }, { 0x5746F87E, ~0u }, { 0x41820024, ~0u },
    { 0x80170000, ~0u }, { 0x28000000, ~0u }, { 0x418200F8, ~0u }, { 0x80170000, ~0u }, { 0x7C060214, ~0u },
    { 0x7C00A840, ~0u }, { 0x40800008, ~0u }, { 0x480000E4, ~0u }, { 0x38000019, ~0u }, { 0x7C600430, ~0u },
    { 0x7CA00039, ~0u }, { 0x38970004, ~0u }, { 0x41820024, ~0u }, { 0x80040000, ~0u }, { 0x28000000, ~0u },
    { 0x418200C4, ~0u }, { 0x80040000, ~0u }, { 0x7C060214, ~0u }, { 0x7C00A840, ~0u }, { 0x40800008, ~0u },
    { 0x480000B0, ~0u }, { 0x3800001A, ~0u }, { 0x7C600430, ~0u }, { 0x7CA00039, ~0u }, { 0x38840004, ~0u },
    { 0x41820024, ~0u }, { 0x80040000, ~0u }, { 0x28000000, ~0u }, { 0x41820090, ~0u }, { 0x80040000, ~0u },
    { 0x7C060214, ~0u }, { 0x7C00A840, ~0u }, { 0x40800008, ~0u }, { 0x4800007C, ~0u }, { 0x3800001B, ~0u },
    { 0x7C600430, ~0u }, { 0x7CA00039, ~0u }, { 0x38840004, ~0u }, { 0x41820024, ~0u }, { 0x80040000, ~0u },
    { 0x28000000, ~0u }, { 0x4182005C, ~0u }, { 0x80040000, ~0u }, { 0x7C060214, ~0u }, { 0x7C00A840, ~0u },
    { 0x40800008, ~0u }, { 0x48000048, ~0u }, { 0x3AC00000, ~0u }, { 0x92D70000, ~0u }, { 0x3ABC01A0, ~0u },
    { 0x92DC01E4, ~0u }, { 0x92DC01E8, ~0u }, { 0x92DC01EC, ~0u }, { 0x81950000, ~0u }, { 0x280C0000, ~0u },
    { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x387E0000, ~0u }, { 0x389F0000, ~0u }, { 0x4E800021, ~0u },
    { 0x3AD60001, ~0u }, { 0x2C160004, ~0u }, { 0x3AB50004, ~0u }, { 0x4180FFD8, ~0u }, { 0xBAA1001C, ~0u },
    { 0x8001004C, ~0u }, { 0x38210048, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kSiComplete2[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3C60CC00, ~0u }, { 0x90010004, ~0u }, { 0x9421FFE0, ~0u }, { 0x93E1001C, ~0u },
    { 0x93C10018, ~0u }, { 0x3BC36400, ~0u }, { 0x93A10014, ~0u }, { 0x3BBE0034, ~0u }, { 0x93810010, ~0u },
    { 0x80036434, ~0u }, { 0x83836438, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x64008000, ~0u }, { 0x5400003C, ~0u },
    { 0x901E0034, ~0u }, { 0x3BE30000, 0xFFFF0000 }, { 0x801F0000, ~0u }, { 0x2C00FFFF, ~0u }, { 0x41820274, ~0u },
    { 0x48000001, kBl }, { 0x80DF0000, ~0u }, { 0x3CA00000, 0xFFFF0000 }, { 0x38050000, 0xFFFF0000 }, { 0x54C51838, ~0u },
    { 0x7CA02A14, ~0u }, { 0x90850004, ~0u }, { 0x38DF0008, ~0u }, { 0x38800000, ~0u }, { 0x90650000, ~0u },
    { 0x801F0008, ~0u }, { 0x80BF000C, ~0u }, { 0x5407F0BE, ~0u }, { 0x28070000, ~0u }, { 0x408100A0, ~0u },
    { 0x28070008, ~0u }, { 0x3867FFF8, ~0u }, { 0x40810234, ~0u }, { 0x38030007, ~0u }, { 0x5400E8FE, ~0u },
    { 0x28030000, ~0u }, { 0x7C0903A6, ~0u }, { 0x40810220, ~0u }, { 0x801E0080, ~0u }, { 0x38840008, ~0u },
    { 0x90050000, ~0u }, { 0x801E0084, ~0u }, { 0x90050004, ~0u }, { 0x801E0088, ~0u }, { 0x90050008, ~0u },
    { 0x801E008C, ~0u }, { 0x9005000C, ~0u }, { 0x801E0090, ~0u }, { 0x90050010, ~0u }, { 0x801E0094, ~0u },
    { 0x90050014, ~0u }, { 0x801E0098, ~0u }, { 0x90050018, ~0u }, { 0x801E009C, ~0u }, { 0x3BDE0020, ~0u },
    { 0x9005001C, ~0u }, { 0x38A50020, ~0u }, { 0x4200FFB4, ~0u }, { 0x480001CC, ~0u }, { 0x7C043850, ~0u },
    { 0x7C043840, ~0u }, { 0x7C0903A6, ~0u }, { 0x4080001C, ~0u }, { 0x80030080, ~0u }, { 0x38630004, ~0u },
    { 0x38840001, ~0u }, { 0x90050000, ~0u }, { 0x38A50004, ~0u }, { 0x4200FFEC, ~0u }, { 0x80060000, ~0u },
    { 0x540307BF, ~0u }, { 0x41820110, ~0u }, { 0x3CC0CC00, ~0u }, { 0x38C66400, ~0u }, { 0x5480103A, ~0u },
    { 0x7C860214, ~0u }, { 0x80C40080, ~0u }, { 0x38800000, ~0u }, { 0x408100F4, ~0u }, { 0x28030008, ~0u },
    { 0x38E3FFF8, ~0u }, { 0x408100BC, ~0u }, { 0x38070007, ~0u }, { 0x5400E8FE, ~0u }, { 0x28070000, ~0u },
    { 0x7C0903A6, ~0u }, { 0x408100A8, ~0u }, { 0x20040003, ~0u }, { 0x54071838, ~0u }, { 0x38040001, ~0u },
    { 0x7CC73C30, ~0u }, { 0x20000003, ~0u }, { 0x98E50000, ~0u }, { 0x54001838, ~0u }, { 0x38E40002, ~0u },
    { 0x7CC00430, ~0u }, { 0x20E70003, ~0u }, { 0x98050001, ~0u }, { 0x54E71838, ~0u }, { 0x7CCC3C30, ~0u },
    { 0x7CE400D0, ~0u }, { 0x99850002, ~0u }, { 0x54E81838, ~0u }, { 0x38E40004, ~0u }, { 0x7CCB4430, ~0u },
    { 0x20E70003, ~0u }, { 0x99650003, ~0u }, { 0x54E81838, ~0u }, { 0x38E40005, ~0u }, { 0x7CCA4430, ~0u },
    { 0x20E70003, ~0u }, { 0x99450004, ~0u }, { 0x54E81838, ~0u }, { 0x7CC94430, ~0u }, { 0x38E40006, ~0u },
    { 0x99250005, ~0u }, { 0x21070003, ~0u }, { 0x38E40007, ~0u }, { 0x55081838, ~0u }, { 0x7CC84430, ~0u },
    { 0x20E70003, ~0u }, { 0x99050006, ~0u }, { 0x54E71838, ~0u }, { 0x7CC73C30, ~0u }, { 0x98E50007, ~0u },
    { 0x38A50008, ~0u }, { 0x38840008, ~0u }, { 0x4200FF60, ~0u }, { 0x7C041850, ~0u }, { 0x7C041840, ~0u },
    { 0x7C0903A6, ~0u }, { 0x40800020, ~0u }, { 0x20040003, ~0u }, { 0x54001838, ~0u }, { 0x7CC00430, ~0u },
    { 0x98050000, ~0u }, { 0x38A50001, ~0u }, { 0x38840001, ~0u }, { 0x4200FFE8, ~0u }, { 0x801D0000, ~0u },
    { 0x54000085, ~0u }, { 0x4182004C, ~0u }, { 0x807F0000, ~0u }, { 0x20030003, ~0u }, { 0x54001838, ~0u },
    { 0x7F9C0430, ~0u }, { 0x579C073E, ~0u }, { 0x57800739, ~0u }, { 0x41820020, ~0u }, { 0x5460103A, ~0u },
    { 0x7C7F0214, ~0u }, { 0x84030014, ~0u }, { 0x54000631, ~0u }, { 0x4082000C, ~0u }, { 0x38000008, ~0u },
    { 0x90030000, ~0u }, { 0x281C0000, ~0u }, { 0x40820030, ~0u }, { 0x3B800004, ~0u }, { 0x48000028, ~0u },
    { 0x48000001, kBl }, { 0x80DF0000, ~0u }, { 0x3CA00000, 0xFFFF0000 }, { 0x38050000, 0xFFFF0000 }, { 0x54C51838, ~0u },
    { 0x7CA02A14, ~0u }, { 0x90850004, ~0u }, { 0x3B800000, ~0u }, { 0x90650000, ~0u }, { 0x3800FFFF, ~0u },
    { 0x901F0000, ~0u }, { 0x7F83E378, ~0u }, { 0x48000018, ~0u }, { 0x3C60CC00, ~0u }, { 0x5480103A, ~0u },
    { 0x38636400, ~0u }, { 0x7C630214, ~0u }, { 0x4BFFFE28, ~0u }, { 0x80010024, ~0u }, { 0x83E1001C, ~0u },
    { 0x83C10018, ~0u }, { 0x83A10014, ~0u }, { 0x83810010, ~0u }, { 0x38210020, ~0u }, { 0x7C0803A6, ~0u },
    { 0x4E800020, ~0u } };
const uint32_t kSiTransfer2[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3D200000, 0xFFFF0000 }, { 0x90010004, ~0u }, { 0x9421FFB8, ~0u }, { 0xBF21002C, ~0u },
    { 0x3B430000, ~0u }, { 0x3B640000, ~0u }, { 0x3B850000, ~0u }, { 0x3BA60000, ~0u }, { 0x3BC70000, ~0u },
    { 0x3BE80000, ~0u }, { 0x3B290000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x80190000, ~0u }, { 0x2C00FFFF, ~0u },
    { 0x41820010, ~0u }, { 0x48000001, kBl }, { 0x38600000, ~0u }, { 0x480001B0, ~0u }, { 0x3CC0CC00, ~0u },
    { 0x57401838, ~0u }, { 0x80E66438, ~0u }, { 0x3C800F00, ~0u }, { 0x7C800630, ~0u }, { 0x7CE70038, ~0u },
    { 0x90E66438, ~0u }, { 0x381C0003, ~0u }, { 0x5404F0BE, ~0u }, { 0x93590000, ~0u }, { 0x28040000, ~0u },
    { 0x38A00000, ~0u }, { 0x93F90010, ~0u }, { 0x93D90008, ~0u }, { 0x93B9000C, ~0u }, { 0x408100A4, ~0u },
    { 0x28040008, ~0u }, { 0x38E4FFF8, ~0u }, { 0x4081014C, ~0u }, { 0x38070007, ~0u }, { 0x5400E8FE, ~0u },
    { 0x28070000, ~0u }, { 0x7C0903A6, ~0u }, { 0x38FB0000, ~0u }, { 0x38C66400, ~0u }, { 0x40810130, ~0u },
    { 0x80070000, ~0u }, { 0x38A50008, ~0u }, { 0x90060080, ~0u }, { 0x80070004, ~0u }, { 0x90060084, ~0u },
    { 0x80070008, ~0u }, { 0x90060088, ~0u }, { 0x8007000C, ~0u }, { 0x9006008C, ~0u }, { 0x80070010, ~0u },
    { 0x90060090, ~0u }, { 0x80070014, ~0u }, { 0x90060094, ~0u }, { 0x80070018, ~0u }, { 0x90060098, ~0u },
    { 0x8007001C, ~0u }, { 0x38E70020, ~0u }, { 0x9006009C, ~0u }, { 0x38C60020, ~0u }, { 0x4200FFB4, ~0u },
    { 0x480000DC, ~0u }, { 0x7C052050, ~0u }, { 0x7C052040, ~0u }, { 0x7C0903A6, ~0u }, { 0x40800018, ~0u },
    { 0x80060000, ~0u }, { 0x38C60004, ~0u }, { 0x90070080, ~0u }, { 0x38E70004, ~0u }, { 0x4200FFF0, ~0u },
    { 0x3C80CC00, ~0u }, { 0x38C46400, ~0u }, { 0x84060034, ~0u }, { 0x38800001, ~0u }, { 0x90010024, ~0u },
    { 0x281F0000, ~0u }, { 0x88010024, ~0u }, { 0x50803E30, ~0u }, { 0x98010024, ~0u }, { 0x41820008, ~0u },
    { 0x48000008, ~0u }, { 0x38800000, ~0u }, { 0x88010024, ~0u }, { 0x50803672, ~0u }, { 0x281C0080, ~0u },
    { 0x98010024, ~0u }, { 0x4082000C, ~0u }, { 0x38000000, ~0u }, { 0x48000008, ~0u }, { 0x7F80E378, ~0u },
    { 0x5404063E, ~0u }, { 0x88010025, ~0u }, { 0x5080067E, ~0u }, { 0x281E0080, ~0u }, { 0x98010025, ~0u },
    { 0x4082000C, ~0u }, { 0x38000000, ~0u }, { 0x48000008, ~0u }, { 0x7FC0F378, ~0u }, { 0x5404063E, ~0u },
    { 0x88010026, ~0u }, { 0x5080067E, ~0u }, { 0x98010026, ~0u }, { 0x38800001, ~0u }, { 0x88010027, ~0u },
    { 0x53400F7C, ~0u }, { 0x98010027, ~0u }, { 0x88010027, ~0u }, { 0x508007FE, ~0u }, { 0x98010027, ~0u },
    { 0x80010024, ~0u }, { 0x90060000, ~0u }, { 0x48000001, kBl }, { 0x38600001, ~0u }, { 0x4800001C, ~0u },
    { 0x3CC0CC00, ~0u }, { 0x54A0103A, ~0u }, { 0x38E66400, ~0u }, { 0x7CDB0214, ~0u }, { 0x7CE70214, ~0u },
    { 0x4BFFFF14, ~0u }, { 0xBB21002C, ~0u }, { 0x8001004C, ~0u }, { 0x38210048, ~0u }, { 0x7C0803A6, ~0u },
    { 0x4E800020, ~0u } };
const uint32_t kSiResponse[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3C800000, 0xFFFF0000 }, { 0x90010004, ~0u }, { 0x9421FFD8, ~0u }, { 0x93E10024, ~0u },
    { 0x3BE40000, 0xFFFF0000 }, { 0x93C10020, ~0u }, { 0x3BC30000, ~0u }, { 0x93A1001C, ~0u }, { 0x48000001, kBl },
    { 0x3C80CC00, ~0u }, { 0x201E0003, ~0u }, { 0x83A46438, ~0u }, { 0x54001838, ~0u }, { 0x7FBD0430, ~0u },
    { 0x57A00739, ~0u }, { 0x41820028, ~0u }, { 0x3C800000, 0xFFFF0000 }, { 0x57C5103A, ~0u }, { 0x38040000, 0xFFFF0000 },
    { 0x7C802A14, ~0u }, { 0x80040000, ~0u }, { 0x54000631, ~0u }, { 0x4082000C, ~0u }, { 0x38000008, ~0u },
    { 0x90040000, ~0u }, { 0x48000001, kBl }, { 0x57A006B5, ~0u }, { 0x41820044, ~0u }, { 0x1C9E000C, ~0u },
    { 0x3C60CC00, ~0u }, { 0x38036400, ~0u }, { 0x7C602214, ~0u }, { 0x57C41838, ~0u }, { 0x80030004, ~0u },
    { 0x7CDF2214, ~0u }, { 0x900601C0, ~0u }, { 0x57C0103A, ~0u }, { 0x7C9F0214, ~0u }, { 0x80A30008, ~0u },
    { 0x38000001, ~0u }, { 0x38600001, ~0u }, { 0x90A601C4, ~0u }, { 0x900401B0, ~0u }, { 0x48000008, ~0u },
    { 0x38600000, ~0u }, { 0x8001002C, ~0u }, { 0x83E10024, ~0u }, { 0x83C10020, ~0u }, { 0x83A1001C, ~0u },
    { 0x38210028, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };

// The Wii SDK's SIInterruptHandler, CompleteTransfer and __SITransfer (two builds each)
#include "native_si_wii.inc"

constexpr uint32_t kCsr = 0x34, kSr = 0x38, kBuf = 0x80;   // SI registers (offsets from 0xCC006400)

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

uint32_t LisAddi(uint32_t f, uint32_t hi, uint32_t lo)
{
    return (Read32(f + 4 * hi) << 16) + (uint32_t)(int16_t)(Read32(f + 4 * lo) & 0xFFFF);
}

// A game function called from here: up to six arguments and a 64-bit seventh (r9:r10); its result
// (r3, and r4 for a 64-bit one)
uint64_t CallGame(PPCContext& ctx, uint8_t* base, uint32_t fn, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0,
                  uint32_t d = 0, uint32_t e = 0, uint32_t g = 0, uint64_t h = 0)
{
    const uint32_t lr = ctx.lr;
    ctx.r[3] = a;
    ctx.r[4] = b;
    ctx.r[5] = c;
    ctx.r[6] = d;
    ctx.r[7] = e;
    ctx.r[8] = g;
    ctx.r[9] = (uint32_t)(h >> 32);
    ctx.r[10] = (uint32_t)h;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, fn);
    ctx.lr = lr;
    return ((uint64_t)(uint32_t)ctx.r[3] << 32) | (uint32_t)ctx.r[4];
}

bool NoNative() { return getenv("RECOMP_NO_NATIVE_SI") != nullptr; }

// The library's state, from its functions' code
struct SiVars
{
    int irq = -1, transfer = -1, response = -1;
    // SIInterruptHandler (with its CompleteTransfer)
    uint32_t si = 0, packets = 0, xferTime = 0, typeTime = 0, typeCmd = 0, getTypeCb = 0;
    uint32_t systemTime = 0, siTransferFn = 0, cancelAlarm = 0, currentLine = 0, responseFn = 0, lowTransferFn = 0;
    // __SITransfer
    uint32_t siT = 0, disableT = 0, restoreT = 0;
    // SIGetResponseRaw
    uint32_t inputs = 0, types = 0, disableR = 0, restoreR = 0;
    // Where the builds differ (the GameCube builds' values; the Wii SDK's set by its scan): the
    // types' place in Si (si + 88: after the callback; the Wii's one word further), the alarms'
    // place and size in the packets block, the handler's frame, the input's VI lines and the RDST
    // handlers in the packets block
    uint32_t typesOff = 88, alarmOff = 128, alarmStride = 40, frameSize = 72, vcountOff = 480, handlersOff = 416;
    // The Wii SDK's SIInterruptHandler does SIGetResponseRaw's work itself: its inputs and their
    // flags in the packets block, its own OSDisableInterrupts / OSRestoreInterrupts calls
    bool inlineResponse = false;
    uint32_t inputsOff = 0, validOff = 0, disableI = 0, restoreI = 0;
} s_si;

// Melee's CompleteTransfer: the 2001-2002 build with its epilogue scheduled otherwise (mtlr
// before the register restores, words 186-189)
bool CompleteIsMeleeBuild(uint32_t f)
{
    static const uint32_t kEpilogue[] = { 0x7C0803A6, 0x83A10014, 0x83810010, 0x38210020 };
    for (uint32_t i = 0; i < std::size(kSiComplete2); i++)
    {
        const uint32_t want = i >= 186 && i <= 189 ? kEpilogue[i - 186] : kSiComplete2[i][0];
        const uint32_t mask = i >= 186 && i <= 189 ? ~0u : kSiComplete2[i][1];
        if ((Read32(f + 4 * i) & mask) != want) return false;
    }
    return true;
}

// The SDK's CompleteTransfer: the transfer acknowledged, its answer copied out of the I/O buffer,
// its error (a port that didn't answer is "no response" unless a type check is under way) or its
// time noted; the channel free again. Returns the channel's error bits (0: none)
uint32_t CompleteTransfer(PPCContext& ctx, uint8_t* base)
{
    const SiVars& v = s_si;
    const uint32_t si = v.si;
    const uint32_t csr = SI_Read32(kCsr);
    uint32_t sr = SI_Read32(kSr);
    SI_Write32(kCsr, (csr | 0x80000000) & ~1u);   // TCINT acknowledged, TSTART off
    const int32_t chan = (int32_t)Read32(si + 68);
    if (chan == -1) return sr;
    const uint64_t now = CallGame(ctx, base, v.systemTime);
    Write32(v.xferTime + 8 * (uint32_t)chan, (uint32_t)(now >> 32));
    Write32(v.xferTime + 8 * (uint32_t)chan + 4, (uint32_t)now);
    const uint32_t bytes = Read32(si + 76);
    uint32_t input = Read32(si + 80), i = 0;
    for (; i < bytes / 4; i++, input += 4) Write32(input, SI_Read32(kBuf + 4 * i));
    if (const uint32_t rest = bytes & 3)
    {
        const uint32_t word = SI_Read32(kBuf + 4 * i);
        for (uint32_t k = 0; k < rest; k++) Write8(input + k, (uint8_t)(word >> ((3 - k) * 8)));
    }
    if (SI_Read32(kCsr) & 0x20000000)   // COMERR
    {
        sr = (sr >> (8 * (3 - (uint32_t)chan))) & 0xF;
        const uint32_t type = si + v.typesOff + 4 * (uint32_t)chan;
        if ((sr & 8) && !(Read32(type) & 0x80)) Write32(type, 8);   // SI_ERROR_NO_RESPONSE
        if (sr == 0) sr = 4;   // SI_ERROR_COLLISION
    }
    else
    {
        const uint64_t t = CallGame(ctx, base, v.systemTime);
        Write32(v.typeTime + 8 * (uint32_t)chan, (uint32_t)(t >> 32));
        Write32(v.typeTime + 8 * (uint32_t)chan + 4, (uint32_t)t);
        sr = 0;
    }
    Write32(si + 68, 0xFFFFFFFF);
    return sr;
}

} // namespace

// static void SIInterruptHandler(__OSInterrupt interrupt, OSContext* context)
PPC_OVERRIDE(SIInterruptHandler)
{
    SiVars& v = s_si;
    if (v.irq < 0)
    {
        const uint32_t f = GameAddr(GA::SIInterruptHandler);
        const uint32_t complete = f ? BlTarget(f + 4 * 17) : 0;
        // the 2003-2005 build, or the 2001-2002 one (its Si address 68 past the later builds' base)
        const bool later = f && Matches(f, kSiIrq, std::size(kSiIrq)) && Matches(complete, kSiComplete, std::size(kSiComplete));
        const bool early = f && !later && Matches(f, kSiIrq2, std::size(kSiIrq2)) &&
                           (Matches(complete, kSiComplete2, std::size(kSiComplete2)) || CompleteIsMeleeBuild(complete));
        // the Wii SDK's (build A or B, its CompleteTransfer the same build)
        const bool wii = f && !later && !early &&
                         ((Matches(f, kSiIrqWiiA, std::size(kSiIrqWiiA)) && Matches(complete, kSiCompleteWiiA, std::size(kSiCompleteWiiA))) ||
                          (Matches(f, kSiIrqWiiB, std::size(kSiIrqWiiB)) && Matches(complete, kSiCompleteWiiB, std::size(kSiCompleteWiiB))));
        v.irq = !NoNative() && (later || early || wii);
        if (v.irq && wii)
        {
            // (by word index in both Wii builds; Si's address from its channel field, so the
            // native code's offsets are the later GameCube builds')
            v.packets = LisAddi(f, 6, 10);
            v.si = LisAddi(f, 15, 16) - 68;
            v.getTypeCb = LisAddi(f, 102, 106);
            v.typeCmd = (uint32_t)ctx.r[13] + (uint32_t)(int16_t)(Read32(f + 4 * 110) & 0xFFFF);
            v.systemTime = BlTarget(f + 4 * 37);
            v.lowTransferFn = BlTarget(f + 4 * 53);
            v.cancelAlarm = BlTarget(f + 4 * 59);
            v.siTransferFn = BlTarget(f + 4 * 118);
            v.currentLine = BlTarget(f + 4 * 123);
            v.disableI = BlTarget(f + 4 * 139);
            v.restoreI = BlTarget(f + 4 * 150);
            v.xferTime = LisAddi(complete, 18, 21);
            v.typeTime = LisAddi(complete, 170, 172);
            v.typesOff = 92;   // (Si +24)
            v.alarmOff = 192, v.alarmStride = 48, v.frameSize = 80;
            v.inlineResponse = true;
            v.inputsOff = 384, v.validOff = 416, v.vcountOff = 432, v.handlersOff = 448;
        }
        else if (v.irq)
        {
            v.packets = LisAddi(f, 3, 9);
            v.si = LisAddi(f, 4, 10) - (early ? 68 : 0);   // (the native code uses the later builds' offsets)
            v.getTypeCb = LisAddi(f, 98, 104);
            v.typeCmd = (uint32_t)ctx.r[13] + (uint32_t)(int16_t)(Read32(f + 4 * 107) & 0xFFFF);
            v.systemTime = BlTarget(f + 4 * 34);
            v.lowTransferFn = BlTarget(f + 4 * 50);
            v.cancelAlarm = BlTarget(f + 4 * 56);
            v.siTransferFn = BlTarget(f + 4 * 111);
            v.currentLine = BlTarget(f + 4 * 116);
            v.responseFn = BlTarget(f + 4 * 125);
            v.xferTime = LisAddi(complete, 22, 23);
            v.typeTime = LisAddi(complete, 167, 168);
        }
        LOG_INFO("native SI: SIInterruptHandler {}",
                 v.irq ? (early ? "natively (the 2001-2002 build)" : wii ? "natively (the Wii SDK's)" : "natively") : "stays the game's");
    }
    if (!v.irq)
    {
        PPC_ORIGINAL(SIInterruptHandler);
        return;
    }
    const uint32_t interrupt = (uint32_t)ctx.r[3], context = (uint32_t)ctx.r[4];
    // a stack frame of the library's size (72 bytes; the Wii's 80), so calls from here have one
    const uint32_t sp = (uint32_t)ctx.r[1], frame = sp - v.frameSize;
    Write32(frame, sp);
    ctx.r[1] = frame;
    const uint32_t si = v.si, packets = v.packets;
    const uint32_t reg = SI_Read32(kCsr);

    if ((reg & 0xC0000000) == 0xC0000000)   // a transfer complete (TCINT with its mask)
    {
        const int32_t chan = (int32_t)Read32(si + 68);
        const uint32_t sr = CompleteTransfer(ctx, base);
        const uint32_t callback = Read32(si + 84);
        Write32(si + 84, 0);
        // the next queued packet whose time has come: started (and its alarm cancelled)
        int32_t c = chan;
        for (int i = 0; i < 4; i++)
        {
            c = (c + 1) % 4;
            const uint32_t p = packets + 32 * (uint32_t)c;
            if ((int32_t)Read32(p) == -1) continue;
            const uint64_t now = CallGame(ctx, base, v.systemTime);
            const int64_t fire = (int64_t)(((uint64_t)Read32(p + 24) << 32) | Read32(p + 28));
            if ((int64_t)now < fire) continue;
            if ((uint32_t)(CallGame(ctx, base, v.lowTransferFn, Read32(p), Read32(p + 4), Read32(p + 8), Read32(p + 12),
                                    Read32(p + 16), Read32(p + 20)) >> 32))   // __SITransfer
            {
                CallGame(ctx, base, v.cancelAlarm, packets + v.alarmOff + v.alarmStride * (uint32_t)c);
                Write32(p, 0xFFFFFFFF);
            }
            break;
        }
        if (callback) CallGame(ctx, base, callback, (uint32_t)chan, sr, context);
        SI_Write32(kSr, SI_Read32(kSr) & (0x0F000000u >> (8 * (uint32_t)chan)));   // (the channel's errors cleared)
        // a port whose type is still "busy" (a type check started while a transfer ran): asked again
        const uint32_t type = si + v.typesOff + 4 * (uint32_t)chan;
        if (Read32(type) == 0x80 && (int32_t)Read32(packets + 32 * (uint32_t)chan) == -1 && (int32_t)Read32(si + 68) != chan)
        {
            const uint32_t perUs = (uint32_t)(((uint64_t)0x431BDE83u * (Read32(0x800000F8) >> 2)) >> 32) >> 15;
            CallGame(ctx, base, v.siTransferFn, (uint32_t)chan, v.typeCmd, 1, type, 3, v.getTypeCb, (uint64_t)((perUs * 65) >> 3));
        }
    }
    if ((reg & 0x18000000) == 0x18000000)   // the polled input is ready (RDSTINT with its mask)
    {
        const uint32_t lineNow = (uint32_t)(CallGame(ctx, base, v.currentLine) >> 32) + 1;   // VIGetCurrentLine() + 1
        const uint32_t poll = Read32(si + 72), x = (poll >> 16) & 0x3FF;
        const uint32_t vcounts = packets + v.vcountOff;
        for (uint32_t i = 0; i < 4; i++)
        {
            bool got;
            if (v.inlineResponse)
            {
                // the Wii SDK's: SIGetResponseRaw's steps here (its error check with interrupts
                // off; the channel's two input words, if it has them, into the packets block)
                const uint32_t enabled = (uint32_t)(CallGame(ctx, base, v.disableI) >> 32);
                const uint32_t sr = SI_Read32(kSr) >> (8 * (3 - i));
                const uint32_t type = si + v.typesOff + 4 * i;
                if ((sr & 8) && !(Read32(type) & 0x80)) Write32(type, 8);   // no response
                CallGame(ctx, base, v.restoreI, enabled);
                got = (sr & 0x20) != 0;   // RDST
                if (got)
                {
                    Write32(packets + v.inputsOff + 8 * i, SI_Read32(12 * i + 4));
                    Write32(packets + v.inputsOff + 8 * i + 4, SI_Read32(12 * i + 8));
                    Write32(packets + v.validOff + 4 * i, 1);
                }
            }
            else
                got = (uint32_t)(CallGame(ctx, base, v.responseFn, i) >> 32) != 0;
            if (got) Write32(vcounts + 4 * i, lineNow);
        }
        bool ready = true;
        for (uint32_t i = 0; i < 4 && ready; i++)
        {
            if (!(poll & (0x80u >> i))) continue;
            const uint32_t vc = Read32(vcounts + 4 * i);
            if (vc == 0 || vc + (x >> 1) < lineNow) ready = false;
        }
        if (ready)
        {
            for (uint32_t i = 0; i < 4; i++) Write32(vcounts + 4 * i, 0);
            for (uint32_t i = 0; i < 4; i++)
                if (const uint32_t h = Read32(packets + v.handlersOff + 4 * i)) CallGame(ctx, base, h, interrupt, context);
        }
    }
    ctx.r[1] = sp;
}

// static BOOL __SITransfer(s32 chan, void* output, u32 outputBytes, void* input, u32 inputBytes, SICallback callback)
PPC_OVERRIDE(__SITransfer)
{
    SiVars& v = s_si;
    if (v.transfer < 0)
    {
        const uint32_t f = GameAddr(GA::__SITransfer);
        const bool later = f && Matches(f, kSiTransfer, std::size(kSiTransfer));
        const bool early = f && !later && Matches(f, kSiTransfer2, std::size(kSiTransfer2));   // (2001-2002)
        // the Wii SDK's (build A or B): the same steps, Si from its channel field as the early build
        const bool wii = f && !later && !early &&
                         (Matches(f, kSiTransferWiiA, std::size(kSiTransferWiiA)) || Matches(f, kSiTransferWiiB, std::size(kSiTransferWiiB)));
        v.transfer = !NoNative() && (later || early || wii);
        if (v.transfer && wii)
        {
            v.siT = LisAddi(f, 12, 13) - 68;
            v.disableT = BlTarget(f + 4 * 11);
            v.restoreT = BlTarget(f + 4 * 16);
        }
        else if (v.transfer)
        {
            v.siT = LisAddi(f, 1, 11) - (early ? 68 : 0);
            v.disableT = BlTarget(f + 4 * 12);
            v.restoreT = BlTarget(f + 4 * 16);
        }
        LOG_INFO("native SI: __SITransfer {}",
                 v.transfer ? (early ? "natively (the 2001-2002 build)" : wii ? "natively (the Wii SDK's)" : "natively") : "stays the game's");
    }
    if (!v.transfer)
    {
        PPC_ORIGINAL(__SITransfer);
        return;
    }
    const uint32_t chan = (uint32_t)ctx.r[3], output = (uint32_t)ctx.r[4], outBytes = (uint32_t)ctx.r[5],
                   input = (uint32_t)ctx.r[6], inBytes = (uint32_t)ctx.r[7], callback = (uint32_t)ctx.r[8];
    const uint32_t si = v.siT;
    const uint32_t enabled = (uint32_t)(CallGame(ctx, base, v.disableT) >> 32);
    if ((int32_t)Read32(si + 68) != -1)   // (a transfer under way)
    {
        CallGame(ctx, base, v.restoreT, enabled);
        ctx.r[3] = 0;
        return;
    }
    SI_Write32(kSr, SI_Read32(kSr) & (0x0F000000u >> (8 * chan)));
    Write32(si + 68, chan);
    Write32(si + 84, callback);
    Write32(si + 76, inBytes);
    Write32(si + 80, input);
    for (uint32_t i = 0; i < (outBytes + 3) / 4; i++) SI_Write32(kBuf + 4 * i, Read32(output + 4 * i));
    uint32_t csr = SI_Read32(kCsr);
    csr |= 0x80000000;   // TCINT (acknowledged)
    csr = (csr & ~0x40000000u) | (callback ? 0x40000000u : 0);   // TCINTMSK
    csr = (csr & ~0x007F0000u) | (((outBytes == 128 ? 0 : outBytes) & 0x7F) << 16);
    csr = (csr & ~0x00007F00u) | (((inBytes == 128 ? 0 : inBytes) & 0x7F) << 8);
    csr = (csr & ~6u) | ((chan << 1) & 6) | 1;   // the channel; TSTART
    SI_Write32(kCsr, csr);
    CallGame(ctx, base, v.restoreT, enabled);
    ctx.r[3] = 1;
}

// BOOL SIGetResponseRaw(s32 chan)
PPC_OVERRIDE(SIGetResponseRaw)
{
    SiVars& v = s_si;
    if (v.response < 0)
    {
        const uint32_t f = GameAddr(GA::SIGetResponseRaw);
        v.response = f && !NoNative() && Matches(f, kSiResponse, std::size(kSiResponse));
        if (v.response)
        {
            v.inputs = LisAddi(f, 1, 5);
            v.types = LisAddi(f, 17, 19);
            v.disableR = BlTarget(f + 4 * 9);
            v.restoreR = BlTarget(f + 4 * 26);
        }
        LOG_INFO("native SI: SIGetResponseRaw {}", v.response ? "natively" : "stays the game's");
    }
    if (!v.response)
    {
        PPC_ORIGINAL(SIGetResponseRaw);
        return;
    }
    const uint32_t chan = (uint32_t)ctx.r[3];
    const uint32_t enabled = (uint32_t)(CallGame(ctx, base, v.disableR) >> 32);
    const uint32_t sr = SI_Read32(kSr) >> (8 * (3 - chan));
    if ((sr & 8) && !(Read32(v.types + 4 * chan) & 0x80)) Write32(v.types + 4 * chan, 8);   // no response
    CallGame(ctx, base, v.restoreR, enabled);
    if (sr & 0x20)   // RDST: the channel's two input words
    {
        Write32(v.inputs + 448 + 8 * chan, SI_Read32(12 * chan + 4));
        Write32(v.inputs + 452 + 8 * chan, SI_Read32(12 * chan + 8));
        Write32(v.inputs + 432 + 4 * chan, 1);
        ctx.r[3] = 1;
    }
    else
        ctx.r[3] = 0;
}

// u32 SISetXY(u32 x, u32 y) (SIBios.c): the serial interface's polling, its lines between polls
// (x) and polls a field (y), put in the library's copy of the poll register (Si.poll: its other
// bits, the ports' enables, kept) and written to the SI (0xCC006430). SISetSamplingRate calls it,
// and the VI retrace (SIRefreshSamplingRate) every time the video mode may have changed: some 58
// SI writes a second in nearly every game. The new poll value is returned. Two builds that write
// the register (21 GameCube games; 13 Wii games through the 0xCD006430 mirror), checked word for
// word: Si's lis/addi (its poll at +4) masked; the first SDK's SISetXY doesn't write it
namespace {
const uint32_t kSetXY0[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x5480402E, ~0u }, { 0x9421FFE8, ~0u }, { 0x93E10014, ~0u },
    { 0x547F801E, ~0u }, { 0x7FFF0378, ~0u }, { 0x48000001, kBl }, { 0x3C800000, 0xFFFF0000 }, { 0x38840000, 0xFFFF0000 },
    { 0x80040004, ~0u }, { 0x38A40004, ~0u }, { 0x3C80CC00, ~0u }, { 0x5400060A, ~0u }, { 0x90050000, ~0u },
    { 0x80050000, ~0u }, { 0x7C00FB78, ~0u }, { 0x90050000, ~0u }, { 0x83E50000, ~0u }, { 0x93E46430, ~0u },
    { 0x48000001, kBl }, { 0x7FE3FB78, ~0u }, { 0x8001001C, ~0u }, { 0x83E10014, ~0u }, { 0x38210018, ~0u },
    { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kSetXY1[][2] = {
    { 0x9421FFF0, ~0u }, { 0x7C0802A6, ~0u }, { 0x90010014, ~0u }, { 0x5480402E, ~0u }, { 0x93E1000C, ~0u },
    { 0x547F801E, ~0u }, { 0x7FFF0378, ~0u }, { 0x48000001, kBl }, { 0x3CA00000, 0xFFFF0000 }, { 0x3C80CD00, ~0u },
    { 0x38A50000, 0xFFFF0000 }, { 0x80050004, ~0u }, { 0x5400060A, ~0u }, { 0x7C1FFB78, ~0u }, { 0x93E50004, ~0u },
    { 0x93E46430, ~0u }, { 0x48000001, kBl }, { 0x7FE3FB78, ~0u }, { 0x83E1000C, ~0u }, { 0x80010014, ~0u },
    { 0x7C0803A6, ~0u }, { 0x38210010, ~0u }, { 0x4E800020, ~0u } };
}

PPC_OVERRIDE(SISetXY)
{
    static int state = -1;
    static uint32_t pollVar = 0;
    PROGRAM_STATICS(state, pollVar);   // (game_addrs.h: checked again in another program)
    if (state < 0)
    {
        const uint32_t f = GameAddr(GA::SISetXY);
        state = 0;
        if (f && !getenv("RECOMP_NO_NATIVE_SI"))
        {
            if (Matches(f, kSetXY0, std::size(kSetXY0))) state = 1, pollVar = LisAddi(f, 8, 9) + 4;
            else if (Matches(f, kSetXY1, std::size(kSetXY1))) state = 1, pollVar = LisAddi(f, 8, 10) + 4;
        }
        LOG_INFO("native SI: SISetXY {}", state ? "natively" : "stays the game's");
    }
    if (!state)
    {
        PPC_ORIGINAL(SISetXY);
        return;
    }
    const uint32_t poll = (((uint32_t)ctx.r[3] << 16) & 0xFFFF0000u) | (((uint32_t)ctx.r[4] << 8) & 0xFFFFFF00u);
    const uint32_t v = (Read32(pollVar) & 0xFC0000FFu) | poll;   // (the ports' enables and the VBlank copy kept)
    Write32(pollVar, v);
    SI_Write32(0x30, v);
    ctx.r[3] = v;
}

// void SISetSamplingRate(u32 msec) (SIBios.c): the controllers' sampling rate, 0-11 ms, kept
// (SamplingRate, small data) and turned into the poll register's lines and count from the
// library's table for the TV format (NTSC, MPAL and EURGB60 share one, PAL has its own at +48),
// the lines doubled when the VI runs at double clock (its clock select, 0xCC00206C, bit 0), then
// SISetXY (native). The VI retrace calls it (through SIRefreshSamplingRate) when the video mode
// may have changed: some 58 reads of the VI clock register a second in nearly every game. A TV
// format the library doesn't know (it reports it and uses rate 0) runs the game's code; the
// format is asked first (VIGetTvFormat, the game's own, no side effects). Three builds
// (GameCube: 21 games; Wii: 8 and 5), checked word for word: the table's lis/addi, SamplingRate
// and the calls by word index
namespace {
const uint32_t kSamplingRate0[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FFE0, ~0u }, { 0x93E1001C, ~0u }, { 0x93C10018, ~0u },
    { 0x93A10014, ~0u }, { 0x3BA30000, ~0u }, { 0x281D000B, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x3BE30000, 0xFFFF0000 },
    { 0x40810008, ~0u }, { 0x3BA0000B, ~0u }, { 0x48000001, kBl }, { 0x93AD0000, 0xFFFF0000 }, { 0x7C7E1B78, ~0u },
    { 0x48000001, kBl }, { 0x2C030002, ~0u }, { 0x41820024, ~0u }, { 0x40800014, ~0u }, { 0x2C030000, ~0u },
    { 0x41820018, ~0u }, { 0x4080001C, ~0u }, { 0x48000020, ~0u }, { 0x2C030005, ~0u }, { 0x41820008, ~0u },
    { 0x48000014, ~0u }, { 0x7FE4FB78, ~0u }, { 0x48000020, ~0u }, { 0x389F0030, ~0u }, { 0x48000018, ~0u },
    { 0x387F0060, ~0u }, { 0x4CC63182, ~0u }, { 0x48000001, kBl }, { 0x3BA00000, ~0u }, { 0x389F0000, ~0u },
    { 0x3C60CC00, ~0u }, { 0xA003206C, ~0u }, { 0x540007FF, ~0u }, { 0x4182000C, ~0u }, { 0x38A00002, ~0u },
    { 0x48000008, ~0u }, { 0x38A00001, ~0u }, { 0x57A3103A, ~0u }, { 0x7C041A2E, ~0u }, { 0x7C641A14, ~0u },
    { 0x88830002, ~0u }, { 0x7C6501D6, ~0u }, { 0x48000001, kBl }, { 0x7FC3F378, ~0u }, { 0x48000001, kBl },
    { 0x80010024, ~0u }, { 0x83E1001C, ~0u }, { 0x83C10018, ~0u }, { 0x83A10014, ~0u }, { 0x38210020, ~0u },
    { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kSamplingRate1[][2] = {
    { 0x9421FFE0, ~0u }, { 0x7C0802A6, ~0u }, { 0x2803000B, ~0u }, { 0x90010024, ~0u }, { 0x93E1001C, ~0u },
    { 0x3FE00000, 0xFFFF0000 }, { 0x3BFF0000, 0xFFFF0000 }, { 0x93C10018, ~0u }, { 0x93A10014, ~0u }, { 0x7C7D1B78, ~0u },
    { 0x40810008, ~0u }, { 0x3BA0000B, ~0u }, { 0x48000001, kBl }, { 0x93AD0000, 0xFFFF0000 }, { 0x7C7E1B78, ~0u },
    { 0x48000001, kBl }, { 0x2C030002, ~0u }, { 0x41820024, ~0u }, { 0x40800014, ~0u }, { 0x2C030000, ~0u },
    { 0x41820018, ~0u }, { 0x4080001C, ~0u }, { 0x48000020, ~0u }, { 0x2C030005, ~0u }, { 0x41820008, ~0u },
    { 0x48000014, ~0u }, { 0x38BF0000, ~0u }, { 0x48000020, ~0u }, { 0x38BF0030, ~0u }, { 0x48000018, ~0u },
    { 0x387F0060, ~0u }, { 0x4CC63182, ~0u }, { 0x48000001, kBl }, { 0x3BA00000, ~0u }, { 0x38BF0000, ~0u },
    { 0x3C60CC00, ~0u }, { 0x57A0103A, ~0u }, { 0xA083206C, ~0u }, { 0x7C650214, ~0u }, { 0x7C05022E, ~0u },
    { 0x548507FE, ~0u }, { 0x88830002, ~0u }, { 0x38650001, ~0u }, { 0x7C6301D6, ~0u }, { 0x48000001, kBl },
    { 0x7FC3F378, ~0u }, { 0x48000001, kBl }, { 0x80010024, ~0u }, { 0x83E1001C, ~0u }, { 0x83C10018, ~0u },
    { 0x83A10014, ~0u }, { 0x7C0803A6, ~0u }, { 0x38210020, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kSamplingRate2[][2] = {
    { 0x9421FFE0, ~0u }, { 0x7C0802A6, ~0u }, { 0x2803000B, ~0u }, { 0x90010024, ~0u }, { 0x93E1001C, ~0u },
    { 0x3FE00000, 0xFFFF0000 }, { 0x3BFF0000, 0xFFFF0000 }, { 0x93C10018, ~0u }, { 0x93A10014, ~0u }, { 0x7C7D1B78, ~0u },
    { 0x40810008, ~0u }, { 0x3BA0000B, ~0u }, { 0x48000001, kBl }, { 0x93AD0000, 0xFFFF0000 }, { 0x7C7E1B78, ~0u },
    { 0x48000001, kBl }, { 0x2C030000, ~0u }, { 0x41820020, ~0u }, { 0x28030002, ~0u }, { 0x41820018, ~0u },
    { 0x28030005, ~0u }, { 0x41820010, ~0u }, { 0x28030001, ~0u }, { 0x41820010, ~0u }, { 0x48000014, ~0u },
    { 0x38BF0000, ~0u }, { 0x48000020, ~0u }, { 0x38BF0030, ~0u }, { 0x48000018, ~0u }, { 0x387F0060, ~0u },
    { 0x4CC63182, ~0u }, { 0x48000001, kBl }, { 0x3BA00000, ~0u }, { 0x38BF0000, ~0u }, { 0x3C60CC00, ~0u },
    { 0x57A0103A, ~0u }, { 0xA083206C, ~0u }, { 0x7C650214, ~0u }, { 0x7C05022E, ~0u }, { 0x548507FE, ~0u },
    { 0x88830002, ~0u }, { 0x38650001, ~0u }, { 0x7C6301D6, ~0u }, { 0x48000001, kBl }, { 0x7FC3F378, ~0u },
    { 0x48000001, kBl }, { 0x80010024, ~0u }, { 0x83E1001C, ~0u }, { 0x83C10018, ~0u }, { 0x83A10014, ~0u },
    { 0x7C0803A6, ~0u }, { 0x38210020, ~0u }, { 0x4E800020, ~0u } };

struct RateBuild
{
    const uint32_t (*table)[2];
    uint32_t n;
    uint16_t hi, lo, rate, tvFormat, setXY;
};
const RateBuild kRateBuilds[] = {
    { kSamplingRate0, (uint32_t)std::size(kSamplingRate0), 8, 9, 13, 15, 47 },
    { kSamplingRate1, (uint32_t)std::size(kSamplingRate1), 5, 6, 13, 15, 44 },
    { kSamplingRate2, (uint32_t)std::size(kSamplingRate2), 5, 6, 13, 15, 43 },
};
}

PPC_OVERRIDE(SISetSamplingRate)
{
    static int state = -1;
    static uint32_t tableAddr = 0, rateVar = 0, tvFormat = 0, setXY = 0;
    PROGRAM_STATICS(state, tableAddr, rateVar, tvFormat, setXY);   // (game_addrs.h: checked again in another program)
    if (state < 0)
    {
        state = 0;
        const uint32_t f = GameAddr(GA::SISetSamplingRate);
        for (const RateBuild& b : kRateBuilds)
            if (f && !NoNative() && Matches(f, b.table, b.n))
            {
                tableAddr = LisAddi(f, b.hi, b.lo);
                rateVar = (uint32_t)ctx.r[13] + (uint32_t)(int16_t)(Read32(f + 4 * b.rate) & 0xFFFF);   // (stw rX,d(r13))
                tvFormat = BlTarget(f + 4 * b.tvFormat);
                setXY = BlTarget(f + 4 * b.setXY);
                state = 1;
                break;
            }
        LOG_INFO("native SI: SISetSamplingRate {}", state ? "natively" : "stays the game's");
    }
    if (!state)
    {
        PPC_ORIGINAL(SISetSamplingRate);
        return;
    }
    const uint32_t msec = (uint32_t)ctx.r[3] > 11 ? 11 : (uint32_t)ctx.r[3];
    const uint32_t sp = (uint32_t)ctx.r[1];
    Write32(sp - 32, sp);
    ctx.r[1] = sp - 32;   // (the library's frame for the calls)
    const uint32_t tv = (uint32_t)(CallGame(ctx, base, tvFormat) >> 32);
    if (tv != 0 && tv != 1 && tv != 2 && tv != 5)   // (a format the library reports: the game's code)
    {
        ctx.r[1] = sp;
        ctx.r[3] = msec;
        PPC_ORIGINAL(SISetSamplingRate);
        return;
    }
    Write32(rateVar, msec);
    const uint32_t xy = tableAddr + (tv == 1 ? 48 : 0) + msec * 4;
    const uint32_t factor = (VI_Read16(0x6C) & 1) ? 2 : 1;   // (the VI's double clock: twice the lines)
    CallGame(ctx, base, setXY, factor * Read16(xy), Read8(xy + 2));
    ctx.r[1] = sp;
}

// Another program in main.dol's place (game_addrs.h): its SI library's functions are checked again there, not
// called at the old program's addresses
ON_PROGRAM_SWITCH(NativeSiProgramSwitched)
{
    s_si = decltype(s_si){};
}
