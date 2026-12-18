// SPDX-License-Identifier: GPL-2.0-or-later
// (the native layer's state about the game's code is kept per program: game_addrs.h)
#define PPC_OVERRIDE_MODE PER_PROGRAM
// The disc layer's low level, natively (docs/fully-native.md: the disc / DVD layer).
//
// The SDK's DVD library reads the disc through the drive interface (DI, 0xCC006000): dvdlow.c's
// Read writes the read command (0xA8000000, the disc offset / 4, the length), the RAM address
// and length, starts the DMA and arms a 10 s (20 s past 10 MB) timeout alarm; when the drive is
// done it interrupts, and __DVDInterruptHandler reads the status register (0x00: transfer done,
// error, break, each with its mask bit), acknowledges what came, looks at the cover register
// (0x04) when a reset or a cover check is pending, starts the next command of a command list
// (a read split in two, a seek) or calls the library's callback. Games streaming from the disc
// made thousands of these register accesses a second (Rebel Strike 5,000, TimeSplitters Future
// Perfect 1,400).
//
// Natively the same steps run here against the runtime's DI (DI_Read32 / DI_Write32), with the
// library's own variables (its small data; its block: the command list at +0, the timeout alarm
// at +0x68, the last read's "current" and "previous" positions at +0xB8 / +0xC4) and the game's
// own OSGetTime / __OSGetSystemTime, OSCancelAlarm / OSSetAlarm, DVDLowSeek, OSClearContext /
// OSSetCurrentContext and callbacks, on a stack frame of the size the library's handler makes
// (its exception context lives in it). Read's builds (21 GameCube games, the 2001-2002 SDKs' and
// the first SDK's) and the handler's four are taken, checked word for word (24 games: 2003-2005,
// 2001-2002, Melee's, Pikmin's and Rogue Leader's, and Luigi's Mansion's); any other runs the
// game's. RECOMP_NO_NATIVE_DVD: the game's own (a test aid).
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
// the library's block and the timeout handler's address (lis/addi), small-data offsets (r13)
const uint32_t kRead[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x38000000, ~0u }, { 0x9421FFD8, ~0u }, { 0x93E10024, ~0u },
    { 0x93C10020, ~0u }, { 0x3BC50000, ~0u }, { 0x93A1001C, ~0u }, { 0x3BA40000, ~0u }, { 0x93810018, ~0u },
    { 0x3B830000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x38000001, ~0u }, { 0x90CD0000, 0xFFFF0000 }, { 0x3CC00000, 0xFFFF0000 },
    { 0x3BE60000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x908D0000, 0xFFFF0000 }, { 0x3C80CC00, ~0u },
    { 0x3C0000A0, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x38846000, ~0u }, { 0x3C60A800, ~0u }, { 0x90640008, ~0u },
    { 0x57C3F0BE, ~0u }, { 0x7C1D0040, ~0u }, { 0x9064000C, ~0u }, { 0x38000003, ~0u }, { 0x93A40010, ~0u },
    { 0x93840014, ~0u }, { 0x93A40018, ~0u }, { 0x93AD0000, 0xFFFF0000 }, { 0x9004001C, ~0u }, { 0x40810038, ~0u },
    { 0x3C608000, ~0u }, { 0x800300F8, ~0u }, { 0x387F0068, ~0u }, { 0x5400F0BE, ~0u }, { 0x1FC00014, ~0u },
    { 0x48000001, kBl }, { 0x3C600000, 0xFFFF0000 }, { 0x38E30000, 0xFFFF0000 }, { 0x38DE0000, ~0u }, { 0x387F0068, ~0u },
    { 0x38A00000, ~0u }, { 0x48000001, kBl }, { 0x48000034, ~0u }, { 0x3C608000, ~0u }, { 0x800300F8, ~0u },
    { 0x387F0068, ~0u }, { 0x5400F0BE, ~0u }, { 0x1FC0000A, ~0u }, { 0x48000001, kBl }, { 0x3C600000, 0xFFFF0000 },
    { 0x38E30000, 0xFFFF0000 }, { 0x38DE0000, ~0u }, { 0x387F0068, ~0u }, { 0x38A00000, ~0u }, { 0x48000001, kBl },
    { 0x8001002C, ~0u }, { 0x83E10024, ~0u }, { 0x83C10020, ~0u }, { 0x83A1001C, ~0u }, { 0x83810018, ~0u },
    { 0x38210028, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kDvdIrq0[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90010004, ~0u }, { 0x9421FD10, ~0u }, { 0xBF6102DC, ~0u },
    { 0x3B840000, ~0u }, { 0x3BC30000, 0xFFFF0000 }, { 0x3BA00000, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u },
    { 0x41820040, ~0u }, { 0x48000001, kBl }, { 0x908D0000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0x906D0000, 0xFFFF0000 },
    { 0x900D0000, 0xFFFF0000 }, { 0x801E00C4, ~0u }, { 0x901E00B8, ~0u }, { 0x801E00C8, ~0u }, { 0x901E00BC, ~0u },
    { 0x801E00CC, ~0u }, { 0x901E00C0, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000001, ~0u }, { 0x40820008, ~0u },
    { 0x63BD0008, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x3C60CC00, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x80036000, ~0u }, { 0x701F002A, ~0u }, { 0x70030054, ~0u }, { 0x57E0083C, ~0u }, { 0x7C7B0038, ~0u },
    { 0x57600673, ~0u }, { 0x41820008, ~0u }, { 0x63BD0008, ~0u }, { 0x576006F7, ~0u }, { 0x41820008, ~0u },
    { 0x63BD0001, ~0u }, { 0x5760077B, ~0u }, { 0x41820008, ~0u }, { 0x63BD0002, ~0u }, { 0x281D0000, ~0u },
    { 0x41820014, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x387E0068, ~0u }, { 0x48000001, kBl },
    { 0x7F60FB78, ~0u }, { 0x3FE0CC00, ~0u }, { 0x901F6000, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u },
    { 0x418200A0, ~0u }, { 0x48000001, kBl }, { 0x3CA08000, ~0u }, { 0x80ED0000, 0xFFFF0000 }, { 0x80C500F8, ~0u },
    { 0x3CA01062, ~0u }, { 0x38A54DD3, ~0u }, { 0x810D0000, 0xFFFF0000 }, { 0x54C6F0BE, ~0u }, { 0x7CA53016, ~0u },
    { 0x54A5D1BE, ~0u }, { 0x1CA500C8, ~0u }, { 0x7CC82010, ~0u }, { 0x7C671910, ~0u }, { 0x38000000, ~0u },
    { 0x6C648000, ~0u }, { 0x6C038000, ~0u }, { 0x7C053010, ~0u }, { 0x7C632110, ~0u }, { 0x7C642110, ~0u },
    { 0x7C6300D1, ~0u }, { 0x4182004C, ~0u }, { 0x3B7F6000, ~0u }, { 0x841B0004, ~0u }, { 0x5403077A, ~0u },
    { 0x54000F7A, ~0u }, { 0x7C600038, ~0u }, { 0x5400077B, ~0u }, { 0x41820024, ~0u }, { 0x818D0000, 0xFFFF0000 },
    { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x7D8803A6, ~0u }, { 0x38600004, ~0u }, { 0x4E800021, ~0u },
    { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x801B0000, ~0u }, { 0x901B0000, ~0u }, { 0x48000058, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x41820040, ~0u }, { 0x3C60CC00, ~0u }, { 0x38A36000, ~0u },
    { 0x84050004, ~0u }, { 0x540407BC, ~0u }, { 0x5403077A, ~0u }, { 0x54000F7A, ~0u }, { 0x7C630038, ~0u },
    { 0x5460077B, ~0u }, { 0x41820008, ~0u }, { 0x63BD0004, ~0u }, { 0x7C602378, ~0u }, { 0x90050000, ~0u },
    { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x48000010, ~0u }, { 0x3C60CC00, ~0u }, { 0x38000000, ~0u },
    { 0x90036004, ~0u }, { 0x57A00739, ~0u }, { 0x41820014, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u },
    { 0x40820008, ~0u }, { 0x57BD0776, ~0u }, { 0x57A007FF, ~0u }, { 0x41820080, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x1C000014, ~0u }, { 0x7C7E002E, ~0u }, { 0x2C030001, ~0u }, { 0x40820030, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x7CDE0214, ~0u }, { 0x38030001, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x80660004, ~0u }, { 0x80860008, ~0u },
    { 0x80A6000C, ~0u }, { 0x80C60010, ~0u }, { 0x48000001, kBl }, { 0x38000001, ~0u }, { 0x48000034, ~0u },
    { 0x2C030002, ~0u }, { 0x40820028, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x7C9E0214, ~0u }, { 0x38030001, ~0u },
    { 0x900D0000, 0xFFFF0000 }, { 0x8064000C, ~0u }, { 0x80840010, ~0u }, { 0x48000001, kBl }, { 0x38000001, ~0u },
    { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u }, { 0x41820018, ~0u }, { 0x48000064, ~0u },
    { 0x3800FFFF, ~0u }, { 0x901E0000, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x38610010, ~0u },
    { 0x48000001, kBl }, { 0x38610010, ~0u }, { 0x48000001, kBl }, { 0x281D0000, ~0u }, { 0x4182002C, ~0u },
    { 0x818D0000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0x280C0000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x41820010, ~0u },
    { 0x7D8803A6, ~0u }, { 0x387D0000, ~0u }, { 0x4E800021, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x38610010, ~0u }, { 0x48000001, kBl }, { 0x7F83E378, ~0u }, { 0x48000001, kBl }, { 0xBB6102DC, ~0u },
    { 0x800102F4, ~0u }, { 0x382102F0, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kDvdIrq1[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90010004, ~0u }, { 0x9421FD18, ~0u }, { 0x93E102E4, ~0u },
    { 0x93C102E0, ~0u }, { 0x3BC30000, 0xFFFF0000 }, { 0x387E0068, ~0u }, { 0x93A102DC, ~0u }, { 0x3BA00000, ~0u },
    { 0x938102D8, ~0u }, { 0x3B840000, ~0u }, { 0x48000001, kBl }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u },
    { 0x41820040, ~0u }, { 0x48000001, kBl }, { 0x908D0000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0x906D0000, 0xFFFF0000 },
    { 0x900D0000, 0xFFFF0000 }, { 0x801E00C4, ~0u }, { 0x901E00B8, ~0u }, { 0x801E00C8, ~0u }, { 0x901E00BC, ~0u },
    { 0x801E00CC, ~0u }, { 0x901E00C0, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000001, ~0u }, { 0x40820008, ~0u },
    { 0x63BD0008, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x3C60CC00, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x80036000, ~0u }, { 0x7004002A, ~0u }, { 0x70030054, ~0u }, { 0x5480083C, ~0u }, { 0x7C630038, ~0u },
    { 0x54600673, ~0u }, { 0x41820008, ~0u }, { 0x63BD0008, ~0u }, { 0x546006F7, ~0u }, { 0x41820008, ~0u },
    { 0x63BD0001, ~0u }, { 0x5460077B, ~0u }, { 0x41820008, ~0u }, { 0x63BD0002, ~0u }, { 0x281D0000, ~0u },
    { 0x4182000C, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x7C602378, ~0u }, { 0x3FE0CC00, ~0u },
    { 0x901F6000, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x4182009C, ~0u }, { 0x48000001, kBl },
    { 0x3CA08000, ~0u }, { 0x80ED0000, 0xFFFF0000 }, { 0x80C500F8, ~0u }, { 0x3CA01062, ~0u }, { 0x38A54DD3, ~0u },
    { 0x810D0000, 0xFFFF0000 }, { 0x54C6F0BE, ~0u }, { 0x7CA53016, ~0u }, { 0x54A5D1BE, ~0u }, { 0x1CA500C8, ~0u },
    { 0x7CC82010, ~0u }, { 0x7C671910, ~0u }, { 0x38000000, ~0u }, { 0x6C648000, ~0u }, { 0x6C038000, ~0u },
    { 0x7C053010, ~0u }, { 0x7C632110, ~0u }, { 0x7C642110, ~0u }, { 0x7C6300D1, ~0u }, { 0x41820048, ~0u },
    { 0x841F6004, ~0u }, { 0x5403077A, ~0u }, { 0x54000F7A, ~0u }, { 0x7C600038, ~0u }, { 0x5400077B, ~0u },
    { 0x41820024, ~0u }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x7D8803A6, ~0u },
    { 0x38600004, ~0u }, { 0x4E800021, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x801F0000, ~0u },
    { 0x901F0000, ~0u }, { 0x48000058, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x41820040, ~0u },
    { 0x3C60CC00, ~0u }, { 0x38A36000, ~0u }, { 0x84050004, ~0u }, { 0x540407BC, ~0u }, { 0x5403077A, ~0u },
    { 0x54000F7A, ~0u }, { 0x7C630038, ~0u }, { 0x5460077B, ~0u }, { 0x41820008, ~0u }, { 0x63BD0004, ~0u },
    { 0x7C602378, ~0u }, { 0x90050000, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x48000010, ~0u },
    { 0x3C60CC00, ~0u }, { 0x38000000, ~0u }, { 0x90036004, ~0u }, { 0x57A00739, ~0u }, { 0x41820014, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x40820008, ~0u }, { 0x57BD0776, ~0u }, { 0x57A007FF, ~0u },
    { 0x41820080, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x1C000014, ~0u }, { 0x7C7E002E, ~0u }, { 0x2C030001, ~0u },
    { 0x40820030, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x7CDE0214, ~0u }, { 0x38030001, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x80660004, ~0u }, { 0x80860008, ~0u }, { 0x80A6000C, ~0u }, { 0x80C60010, ~0u }, { 0x48000001, kBl },
    { 0x38000001, ~0u }, { 0x48000034, ~0u }, { 0x2C030002, ~0u }, { 0x40820028, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x7C9E0214, ~0u }, { 0x38030001, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x8064000C, ~0u }, { 0x80840010, ~0u },
    { 0x48000001, kBl }, { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u },
    { 0x41820018, ~0u }, { 0x48000064, ~0u }, { 0x3800FFFF, ~0u }, { 0x901E0000, ~0u }, { 0x38000000, ~0u },
    { 0x900D0000, 0xFFFF0000 }, { 0x38610010, ~0u }, { 0x48000001, kBl }, { 0x38610010, ~0u }, { 0x48000001, kBl },
    { 0x281D0000, ~0u }, { 0x4182002C, ~0u }, { 0x818D0000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0x280C0000, ~0u },
    { 0x900D0000, 0xFFFF0000 }, { 0x41820010, ~0u }, { 0x7D8803A6, ~0u }, { 0x387D0000, ~0u }, { 0x4E800021, ~0u },
    { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x38610010, ~0u }, { 0x48000001, kBl }, { 0x7F83E378, ~0u },
    { 0x48000001, kBl }, { 0x800102EC, ~0u }, { 0x83E102E4, ~0u }, { 0x83C102E0, ~0u }, { 0x83A102DC, ~0u },
    { 0x838102D8, ~0u }, { 0x382102E8, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kDvdIrq2[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90010004, ~0u }, { 0x9421FD18, ~0u }, { 0x93E102E4, ~0u },
    { 0x93C102E0, ~0u }, { 0x3BC30000, 0xFFFF0000 }, { 0x387E0068, ~0u }, { 0x93A102DC, ~0u }, { 0x3BA00000, ~0u },
    { 0x938102D8, ~0u }, { 0x3B840000, ~0u }, { 0x48000001, kBl }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u },
    { 0x41820040, ~0u }, { 0x48000001, kBl }, { 0x908D0000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0x906D0000, 0xFFFF0000 },
    { 0x900D0000, 0xFFFF0000 }, { 0x801E00C4, ~0u }, { 0x901E00B8, ~0u }, { 0x801E00C8, ~0u }, { 0x901E00BC, ~0u },
    { 0x801E00CC, ~0u }, { 0x901E00C0, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000001, ~0u }, { 0x40820008, ~0u },
    { 0x63BD0008, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x3C60CC00, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x80036000, ~0u }, { 0x7004002A, ~0u }, { 0x70030054, ~0u }, { 0x5480083C, ~0u }, { 0x7C630038, ~0u },
    { 0x54600673, ~0u }, { 0x41820008, ~0u }, { 0x63BD0008, ~0u }, { 0x546006F7, ~0u }, { 0x41820008, ~0u },
    { 0x63BD0001, ~0u }, { 0x5460077B, ~0u }, { 0x41820008, ~0u }, { 0x63BD0002, ~0u }, { 0x281D0000, ~0u },
    { 0x4182000C, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x7C602378, ~0u }, { 0x3FE0CC00, ~0u },
    { 0x901F6000, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x4182009C, ~0u }, { 0x48000001, kBl },
    { 0x3CA08000, ~0u }, { 0x80ED0000, 0xFFFF0000 }, { 0x80C500F8, ~0u }, { 0x3CA01062, ~0u }, { 0x38A54DD3, ~0u },
    { 0x810D0000, 0xFFFF0000 }, { 0x54C6F0BE, ~0u }, { 0x7CA53016, ~0u }, { 0x54A5D1BE, ~0u }, { 0x1CA500C8, ~0u },
    { 0x7CC82010, ~0u }, { 0x7C671910, ~0u }, { 0x38000000, ~0u }, { 0x6C648000, ~0u }, { 0x6C038000, ~0u },
    { 0x7C053010, ~0u }, { 0x7C632110, ~0u }, { 0x7C642110, ~0u }, { 0x7C6300D1, ~0u }, { 0x41820048, ~0u },
    { 0x841F6004, ~0u }, { 0x5403077A, ~0u }, { 0x54000F7A, ~0u }, { 0x7C600038, ~0u }, { 0x5400077B, ~0u },
    { 0x41820024, ~0u }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x7D8803A6, ~0u },
    { 0x38600004, ~0u }, { 0x4E800021, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x801F0000, ~0u },
    { 0x901F0000, ~0u }, { 0x48000058, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x41820040, ~0u },
    { 0x3C60CC00, ~0u }, { 0x38A36000, ~0u }, { 0x84050004, ~0u }, { 0x540407BC, ~0u }, { 0x5403077A, ~0u },
    { 0x54000F7A, ~0u }, { 0x7C630038, ~0u }, { 0x5460077B, ~0u }, { 0x41820008, ~0u }, { 0x63BD0004, ~0u },
    { 0x7C602378, ~0u }, { 0x90050000, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x48000010, ~0u },
    { 0x3C60CC00, ~0u }, { 0x38000000, ~0u }, { 0x90036004, ~0u }, { 0x57A00739, ~0u }, { 0x41820014, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x40820008, ~0u }, { 0x57BD0776, ~0u }, { 0x57A007FF, ~0u },
    { 0x41820080, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x1C000014, ~0u }, { 0x7C7E002E, ~0u }, { 0x2C030001, ~0u },
    { 0x40820030, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x7CDE0214, ~0u }, { 0x38030001, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x80660004, ~0u }, { 0x80860008, ~0u }, { 0x80A6000C, ~0u }, { 0x80C60010, ~0u }, { 0x48000001, kBl },
    { 0x38000001, ~0u }, { 0x48000034, ~0u }, { 0x2C030002, ~0u }, { 0x40820028, ~0u }, { 0x806D0000, 0xFFFF0000 },
    { 0x7C9E0214, ~0u }, { 0x38030001, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x8064000C, ~0u }, { 0x80840010, ~0u },
    { 0x48000001, kBl }, { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u },
    { 0x41820018, ~0u }, { 0x48000064, ~0u }, { 0x3800FFFF, ~0u }, { 0x901E0000, ~0u }, { 0x38000000, ~0u },
    { 0x900D0000, 0xFFFF0000 }, { 0x38610010, ~0u }, { 0x48000001, kBl }, { 0x38610010, ~0u }, { 0x48000001, kBl },
    { 0x281D0000, ~0u }, { 0x4182002C, ~0u }, { 0x818D0000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0x280C0000, ~0u },
    { 0x900D0000, 0xFFFF0000 }, { 0x41820010, ~0u }, { 0x7D8803A6, ~0u }, { 0x387D0000, ~0u }, { 0x4E800021, ~0u },
    { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x38610010, ~0u }, { 0x48000001, kBl }, { 0x7F83E378, ~0u },
    { 0x48000001, kBl }, { 0x800102EC, ~0u }, { 0x83E102E4, ~0u }, { 0x83C102E0, ~0u }, { 0x7C0803A6, ~0u },
    { 0x83A102DC, ~0u }, { 0x838102D8, ~0u }, { 0x382102E8, ~0u }, { 0x4E800020, ~0u } };

// The first SDK's (Luigi's Mansion): build 2 with a second alarm (block +0x90) cancelled after
// the timeout at the start, no StopAtNextInt (no break asked for on the next interrupt) and
// OSGetTime for the time; 3 words fewer, the rest the same
const uint32_t kDvdIrq3[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90010004, ~0u }, { 0x9421FD18, ~0u }, { 0x93E102E4, ~0u },
    { 0x93C102E0, ~0u }, { 0x3BC30000, 0xFFFF0000 }, { 0x387E0068, ~0u }, { 0x93A102DC, ~0u }, { 0x3BA00000, ~0u },
    { 0x938102D8, ~0u }, { 0x3B840000, ~0u }, { 0x48000001, kBl }, { 0x387E0090, ~0u }, { 0x48000001, kBl },
    { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x41820030, ~0u }, { 0x48000001, kBl }, { 0x908D0000, 0xFFFF0000 },
    { 0x38000000, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 }, { 0x801E00C4, ~0u }, { 0x901E00B8, ~0u },
    { 0x801E00C8, ~0u }, { 0x901E00BC, ~0u }, { 0x801E00CC, ~0u }, { 0x901E00C0, ~0u }, { 0x38000000, ~0u },
    { 0x900D0000, 0xFFFF0000 }, { 0x3C60CC00, ~0u }, { 0x80036000, ~0u }, { 0x7004002A, ~0u }, { 0x70030054, ~0u },
    { 0x5480083C, ~0u }, { 0x7C630038, ~0u }, { 0x54600673, ~0u }, { 0x41820008, ~0u }, { 0x63BD0008, ~0u },
    { 0x546006F7, ~0u }, { 0x41820008, ~0u }, { 0x63BD0001, ~0u }, { 0x5460077B, ~0u }, { 0x41820008, ~0u },
    { 0x63BD0002, ~0u }, { 0x281D0000, ~0u }, { 0x4182000C, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x7C602378, ~0u }, { 0x3FE0CC00, ~0u }, { 0x901F6000, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u },
    { 0x4182009C, ~0u }, { 0x48000001, kBl }, { 0x3CA08000, ~0u }, { 0x80ED0000, 0xFFFF0000 }, { 0x80C500F8, ~0u },
    { 0x3CA01062, ~0u }, { 0x38A54DD3, ~0u }, { 0x810D0000, 0xFFFF0000 }, { 0x54C6F0BE, ~0u }, { 0x7CA53016, ~0u },
    { 0x54A5D1BE, ~0u }, { 0x1CA500C8, ~0u }, { 0x7CC82010, ~0u }, { 0x7C671910, ~0u }, { 0x38000000, ~0u },
    { 0x6C648000, ~0u }, { 0x6C038000, ~0u }, { 0x7C053010, ~0u }, { 0x7C632110, ~0u }, { 0x7C642110, ~0u },
    { 0x7C6300D1, ~0u }, { 0x41820048, ~0u }, { 0x841F6004, ~0u }, { 0x5403077A, ~0u }, { 0x54000F7A, ~0u },
    { 0x7C600038, ~0u }, { 0x5400077B, ~0u }, { 0x41820024, ~0u }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u },
    { 0x41820010, ~0u }, { 0x7D8803A6, ~0u }, { 0x38600004, ~0u }, { 0x4E800021, ~0u }, { 0x38000000, ~0u },
    { 0x900D0000, 0xFFFF0000 }, { 0x801F0000, ~0u }, { 0x901F0000, ~0u }, { 0x48000058, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x2C000000, ~0u }, { 0x41820040, ~0u }, { 0x3C60CC00, ~0u }, { 0x38A36000, ~0u }, { 0x84050004, ~0u },
    { 0x540407BC, ~0u }, { 0x5403077A, ~0u }, { 0x54000F7A, ~0u }, { 0x7C630038, ~0u }, { 0x5460077B, ~0u },
    { 0x41820008, ~0u }, { 0x63BD0004, ~0u }, { 0x7C602378, ~0u }, { 0x90050000, ~0u }, { 0x38000000, ~0u },
    { 0x900D0000, 0xFFFF0000 }, { 0x48000010, ~0u }, { 0x3C60CC00, ~0u }, { 0x38000000, ~0u }, { 0x90036004, ~0u },
    { 0x57A00739, ~0u }, { 0x41820014, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x40820008, ~0u },
    { 0x57BD0776, ~0u }, { 0x57A007FF, ~0u }, { 0x41820080, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x1C000014, ~0u },
    { 0x7C7E002E, ~0u }, { 0x2C030001, ~0u }, { 0x40820030, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x7CDE0214, ~0u },
    { 0x38030001, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x80660004, ~0u }, { 0x80860008, ~0u }, { 0x80A6000C, ~0u },
    { 0x80C60010, ~0u }, { 0x48000001, kBl }, { 0x38000001, ~0u }, { 0x48000034, ~0u }, { 0x2C030002, ~0u },
    { 0x40820028, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x7C9E0214, ~0u }, { 0x38030001, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x8064000C, ~0u }, { 0x80840010, ~0u }, { 0x48000001, kBl }, { 0x38000001, ~0u }, { 0x48000008, ~0u },
    { 0x38000000, ~0u }, { 0x2C000000, ~0u }, { 0x41820018, ~0u }, { 0x48000064, ~0u }, { 0x3800FFFF, ~0u },
    { 0x901E0000, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x38610010, ~0u }, { 0x48000001, kBl },
    { 0x38610010, ~0u }, { 0x48000001, kBl }, { 0x281D0000, ~0u }, { 0x4182002C, ~0u }, { 0x818D0000, 0xFFFF0000 },
    { 0x38000000, ~0u }, { 0x280C0000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x41820010, ~0u }, { 0x7D8803A6, ~0u },
    { 0x387D0000, ~0u }, { 0x4E800021, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x38610010, ~0u },
    { 0x48000001, kBl }, { 0x7F83E378, ~0u }, { 0x48000001, kBl }, { 0x800102EC, ~0u }, { 0x83E102E4, ~0u },
    { 0x83C102E0, ~0u }, { 0x7C0803A6, ~0u }, { 0x83A102DC, ~0u }, { 0x838102D8, ~0u }, { 0x382102E8, ~0u },
    { 0x4E800020, ~0u } };
const uint32_t kLowRead[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3CE0CC00, ~0u }, { 0x90010004, ~0u }, { 0x9421FFC0, ~0u }, { 0xBEC10018, ~0u },
    { 0x3B240000, ~0u }, { 0x38876000, ~0u }, { 0x3CE00000, 0xFFFF0000 }, { 0x3BE70000, 0xFFFF0000 }, { 0x3B030000, ~0u },
    { 0x3B450000, ~0u }, { 0x3BDF00CC, ~0u }, { 0x7CDB3378, ~0u }, { 0x93240018, ~0u }, { 0x931F00C4, ~0u },
    { 0x933F00C8, ~0u }, { 0x935F00CC, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x4082002C, ~0u },
    { 0x3800FFFF, ~0u }, { 0x901F0000, ~0u }, { 0x38000000, ~0u }, { 0x38780000, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x38990000, ~0u }, { 0x38BA0000, ~0u }, { 0x38DB0000, ~0u }, { 0x48000001, kBl }, { 0x4800020C, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x28000001, ~0u }, { 0x40820200, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u },
    { 0x4182001C, ~0u }, { 0x38780000, ~0u }, { 0x38990000, ~0u }, { 0x38BA0000, ~0u }, { 0x38DB0000, ~0u },
    { 0x48000001, kBl }, { 0x480001DC, ~0u }, { 0x3BBF00BC, ~0u }, { 0x801E0000, ~0u }, { 0x3B9F00C0, ~0u },
    { 0x807F00BC, ~0u }, { 0x809F00C0, ~0u }, { 0x54178BFE, ~0u }, { 0x3803FFFF, ~0u }, { 0x7C040214, ~0u },
    { 0x54168BFE, ~0u }, { 0x48000001, kBl }, { 0x88030008, ~0u }, { 0x28000000, ~0u }, { 0x4182000C, ~0u },
    { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u }, { 0x4182000C, ~0u },
    { 0x38600005, ~0u }, { 0x48000008, ~0u }, { 0x3860000F, ~0u }, { 0x3816FFFE, ~0u }, { 0x7C170040, ~0u },
    { 0x41810014, ~0u }, { 0x38030003, ~0u }, { 0x7C160214, ~0u }, { 0x7C170040, ~0u }, { 0x4080000C, ~0u },
    { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u }, { 0x4082002C, ~0u },
    { 0x3800FFFF, ~0u }, { 0x901F0000, ~0u }, { 0x38000000, ~0u }, { 0x38780000, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x38990000, ~0u }, { 0x38BA0000, ~0u }, { 0x38DB0000, ~0u }, { 0x48000001, kBl }, { 0x48000130, ~0u },
    { 0x807D0000, ~0u }, { 0x809C0000, ~0u }, { 0x3863FFFF, ~0u }, { 0x801E0000, ~0u }, { 0x7C641A14, ~0u },
    { 0x54638BFE, ~0u }, { 0x54048BFE, ~0u }, { 0x7C032040, ~0u }, { 0x41820010, ~0u }, { 0x38030001, ~0u },
    { 0x7C002040, ~0u }, { 0x408200EC, ~0u }, { 0x48000001, kBl }, { 0x3CA08000, ~0u }, { 0x810D0000, 0xFFFF0000 },
    { 0x800500F8, ~0u }, { 0x3CA01062, ~0u }, { 0x812D0000, 0xFFFF0000 }, { 0x38C00000, ~0u }, { 0x5407F0BE, ~0u },
    { 0x38054DD3, ~0u }, { 0x7C003816, ~0u }, { 0x5400D1BE, ~0u }, { 0x7D292010, ~0u }, { 0x7D081910, ~0u },
    { 0x1CA00005, ~0u }, { 0x6CC48000, ~0u }, { 0x6D038000, ~0u }, { 0x7C092810, ~0u }, { 0x7C632110, ~0u },
    { 0x7C642110, ~0u }, { 0x7C6300D1, ~0u }, { 0x41820028, ~0u }, { 0x3800FFFF, ~0u }, { 0x901F0000, ~0u },
    { 0x38780000, ~0u }, { 0x38990000, ~0u }, { 0x90CD0000, 0xFFFF0000 }, { 0x38BA0000, ~0u }, { 0x38DB0000, ~0u },
    { 0x48000001, kBl }, { 0x48000088, ~0u }, { 0x38000001, ~0u }, { 0x901F0000, ~0u }, { 0x3C60431C, ~0u },
    { 0x3803DE83, ~0u }, { 0x931F0004, ~0u }, { 0x7C003816, ~0u }, { 0x933F0008, ~0u }, { 0x935F000C, ~0u },
    { 0x54008BFE, ~0u }, { 0x1C6001F4, ~0u }, { 0x937F0010, ~0u }, { 0x3800FFFF, ~0u }, { 0x901F0014, ~0u },
    { 0x7CA92810, ~0u }, { 0x7C883110, ~0u }, { 0x5460E8FE, ~0u }, { 0x90CD0000, 0xFFFF0000 }, { 0x7EE50014, ~0u },
    { 0x7EC43114, ~0u }, { 0x387F0040, ~0u }, { 0x48000001, kBl }, { 0x3C600000, 0xFFFF0000 }, { 0x38E30000, 0xFFFF0000 },
    { 0x38D70000, ~0u }, { 0x38B60000, ~0u }, { 0x387F0040, ~0u }, { 0x48000001, kBl }, { 0x48000018, ~0u },
    { 0x38780000, ~0u }, { 0x38990000, ~0u }, { 0x38BA0000, ~0u }, { 0x38DB0000, ~0u }, { 0x48000001, kBl },
    { 0xBAC10018, ~0u }, { 0x38600001, ~0u }, { 0x80010044, ~0u }, { 0x38210040, ~0u }, { 0x7C0803A6, ~0u },
    { 0x4E800020, ~0u } };

bool Matches(uint32_t f, const uint32_t (*table)[2], size_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if ((Read32(f + 4 * i) & table[i][1]) != table[i][0]) return false;
    return true;
}

// The 2001-2002 SDKs' Read (Melee, Pikmin, Rogue Leader, ...): the same code, its epilogue
// scheduled otherwise (mtlr before the register restores, words 63-66)
bool ReadIsEarlyBuild(uint32_t f)
{
    static const uint32_t kEpilogue[] = { 0x7C0803A6, 0x83A1001C, 0x83810018, 0x38210028 };
    for (uint32_t i = 0; i < std::size(kRead); i++)
    {
        const uint32_t want = i >= 63 && i <= 66 ? kEpilogue[i - 63] : kRead[i][0];
        const uint32_t mask = i >= 63 && i <= 66 ? ~0u : kRead[i][1];
        if ((Read32(f + 4 * i) & mask) != want) return false;
    }
    return true;
}

// The first SDK's Read (Luigi's Mansion): the 2001-2002 build without StopAtNextInt (it has no
// "li r0,0; stw r0,StopAtNextInt": word 2 is li r0,1 and the early build's words 11-12 aren't
// there), so its words from 11 on are the early build's from 13 on
bool ReadIsFirstBuild(uint32_t f)
{
    static const uint32_t kEpilogue[] = { 0x7C0803A6, 0x83A1001C, 0x83810018, 0x38210028 };
    for (uint32_t i = 0; i + 2 < std::size(kRead); i++)
    {
        const uint32_t j = i < 11 ? i : i + 2;   // (the same word in the later builds)
        uint32_t want = j >= 63 && j <= 66 ? kEpilogue[j - 63] : kRead[j][0];
        const uint32_t mask = j >= 63 && j <= 66 ? ~0u : kRead[j][1];
        if (i == 2) want = 0x38000001;
        if ((Read32(f + 4 * i) & mask) != want) return false;
    }
    return true;
}

uint32_t BlTarget(uint32_t at)
{
    const uint32_t bl = Read32(at);
    return at + (uint32_t)(((int32_t)(bl << 6)) >> 6 & ~3);
}

// The address a lis (word hi) and the addi after it (word lo) build
uint32_t LisAddi(uint32_t f, uint32_t hi, uint32_t lo)
{
    return (Read32(f + 4 * hi) << 16) + (uint32_t)(int16_t)(Read32(f + 4 * lo) & 0xFFFF);
}

// A small-data variable's address from the load/store at word i of the function at f
uint32_t Sda(const PPCContext& ctx, uint32_t f, uint32_t i)
{
    return (uint32_t)ctx.r[13] + (uint32_t)(int16_t)(Read32(f + 4 * i) & 0xFFFF);
}

// A game function called from here, with up to five arguments; its result (r3, and r4 for a
// 64-bit one)
uint64_t CallGame(PPCContext& ctx, uint8_t* base, uint32_t fn, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0,
                  uint32_t d = 0, uint32_t e = 0)
{
    const uint32_t lr = ctx.lr;
    ctx.r[3] = a;
    ctx.r[4] = b;
    ctx.r[5] = c;
    ctx.r[6] = d;
    ctx.r[7] = e;
    ctx.lr = 0;
    ppc_call_indirect(ctx, base, fn);
    ctx.lr = lr;
    return ((uint64_t)(uint32_t)ctx.r[3] << 32) | (uint32_t)ctx.r[4];
}

bool NoNative() { return getenv("RECOMP_NO_NATIVE_DVD") != nullptr; }

// Read's variables and calls
struct ReadVars
{
    int state = -1;
    uint32_t stopAtNextInt = 0, callback = 0, lastWasRead = 0, issuedHi = 0, issuedLo = 0, lastLength = 0;
    uint32_t alarm = 0, getTime = 0, cancelAlarm = 0, setAlarm = 0, handler20 = 0, handler10 = 0;
} s_read;

// One build of __DVDInterruptHandler: its words and, by word index, where each of its variables'
// loads or stores and each of its calls is
struct IrqShape
{
    const uint32_t (*table)[2];
    size_t n;
    uint16_t frame;     // its stack frame's size
    bool cancelFirst;   // the timeout alarm cancelled on every interrupt (the 2001-2002 SDKs), not only on a cause
    uint8_t lastWasRead, finishedLo, finishedHi, firstRead, stopAtNextInt, resetRequired, resetEndHi, resetEndLo,
        resetCoverCb, waitingCover, breaking, nextCommand, callback;
    uint8_t time, cancelAlarm, read, seek, clearContext, setContext;
    bool alarm2;        // a second alarm (block +0x90) cancelled after the timeout at the start (the first SDK)
};
// (stopAtNextInt 0: the build has no StopAtNextInt)
// 0: 2003-2005 (16 games); 1: 2001-2002 (Sunshine, Animal Crossing, Clone Wars, 4x4 Evolution 2);
// 2: Melee's, Pikmin's and Rogue Leader's (build 1 with another ending); 3: the first SDK's
// (Luigi's Mansion). Their block (the command list) is at words 1 and 6 in all four
const IrqShape kIrqShapes[] = {
    { kDvdIrq0, std::size(kDvdIrq0), 752, false, 8, 12, 14, 15, 22, 47, 58, 62, 84, 95, 118, 124, 165, 11, 49, 137, 148, 160, 162 },
    { kDvdIrq1, std::size(kDvdIrq1), 744, true, 13, 17, 19, 20, 27, 52, 61, 65, 86, 97, 120, 126, 167, 16, 12, 139, 150, 162, 164 },
    { kDvdIrq2, std::size(kDvdIrq2), 744, true, 13, 17, 19, 20, 27, 52, 61, 65, 86, 97, 120, 126, 167, 16, 12, 139, 150, 162, 164 },
    { kDvdIrq3, std::size(kDvdIrq3), 744, true, 15, 19, 21, 22, 0, 49, 58, 62, 83, 94, 117, 123, 164, 18, 12, 136, 147, 159, 161, true },
};

// __DVDInterruptHandler's variables and calls in this game
struct IrqVars
{
    int state = -1;
    const IrqShape* shape = nullptr;
    uint32_t block = 0;
    uint32_t lastWasRead = 0, finishedHi = 0, finishedLo = 0, firstRead = 0, stopAtNextInt = 0, resetRequired = 0;
    uint32_t resetEndHi = 0, resetEndLo = 0, resetCoverCb = 0, waitingCover = 0, breaking = 0, nextCommand = 0, callback = 0;
    uint32_t systemTime = 0, cancelAlarm = 0, read = 0, seek = 0, clearContext = 0, setContext = 0;
} s_irq;

} // namespace

// static void Read(void* addr, u32 length, u32 offset, DVDLowCallback callback)
PPC_OVERRIDE(Read)
{
    ReadVars& v = s_read;
    if (v.state < 0)
    {
        const uint32_t f = GameAddr(GA::Read);
        const bool first = f && !NoNative() && ReadIsFirstBuild(f);
        v.state = f && !NoNative() && (first || Matches(f, kRead, std::size(kRead)) || ReadIsEarlyBuild(f));
        if (v.state)
        {
            // (word indices of the later builds; the first SDK's are 2 fewer from word 13 on)
            const uint32_t d = first ? 2 : 0;
            v.stopAtNextInt = first ? 0 : Sda(ctx, f, 11);   // (the first SDK's Read leaves it alone)
            v.callback = Sda(ctx, f, 13 - d);
            v.lastWasRead = Sda(ctx, f, 16 - d);
            v.issuedLo = Sda(ctx, f, 18 - d);
            v.issuedHi = Sda(ctx, f, 21 - d);
            v.lastLength = Sda(ctx, f, 32 - d);
            v.alarm = LisAddi(f, 14 - d, 15 - d) + 0x68;
            v.getTime = BlTarget(f + 4 * (17 - d));
            v.cancelAlarm = BlTarget(f + 4 * (40 - d));
            v.setAlarm = BlTarget(f + 4 * (46 - d));
            v.handler20 = LisAddi(f, 41 - d, 42 - d);
            v.handler10 = LisAddi(f, 54 - d, 55 - d);
        }
        LOG_INFO("native DVD: Read {}", v.state ? (first ? "natively (the first SDK's)" : "natively") : "stays the game's");
    }
    if (!v.state)
    {
        PPC_ORIGINAL(Read);
        return;
    }
    const uint32_t addr = (uint32_t)ctx.r[3], length = (uint32_t)ctx.r[4], offset = (uint32_t)ctx.r[5],
                   callback = (uint32_t)ctx.r[6];
    if (v.stopAtNextInt) Write32(v.stopAtNextInt, 0);
    Write32(v.callback, callback);
    Write32(v.lastWasRead, 1);
    const uint64_t now = CallGame(ctx, base, v.getTime);   // OSGetTime: LastReadIssued
    Write32(v.issuedLo, (uint32_t)now);
    Write32(v.issuedHi, (uint32_t)(now >> 32));
    // the read command, its RAM address and length, the DMA started
    DI_Write32(0x08, 0xA8000000);
    DI_Write32(0x0C, offset >> 2);
    DI_Write32(0x10, length);
    DI_Write32(0x14, addr);
    DI_Write32(0x18, length);
    Write32(v.lastLength, length);
    DI_Write32(0x1C, 3);
    // the timeout: 20 s for a read past 10 MB, else 10 s (OSSecondsToTicks: bus clock / 4 a second)
    const bool big = length > 0xA00000;
    const uint32_t ticks = (Read32(0x800000F8) >> 2) * (big ? 20 : 10);
    CallGame(ctx, base, v.cancelAlarm, v.alarm);
    CallGame(ctx, base, v.setAlarm, v.alarm, 0, 0, ticks, big ? v.handler20 : v.handler10);
}

// void __DVDInterruptHandler(__OSInterrupt interrupt, OSContext* context)
PPC_OVERRIDE(__DVDInterruptHandler)
{
    IrqVars& v = s_irq;
    if (v.state < 0)
    {
        const uint32_t f = GameAddr(GA::__DVDInterruptHandler);
        v.state = 0;
        for (const IrqShape& sh : kIrqShapes)
            if (f && !NoNative() && Matches(f, sh.table, sh.n))
            {
                v.shape = &sh;
                v.state = 1;
                v.block = LisAddi(f, 1, 6);
                v.lastWasRead = Sda(ctx, f, sh.lastWasRead);
                v.finishedLo = Sda(ctx, f, sh.finishedLo);
                v.finishedHi = Sda(ctx, f, sh.finishedHi);
                v.firstRead = Sda(ctx, f, sh.firstRead);
                v.stopAtNextInt = sh.stopAtNextInt ? Sda(ctx, f, sh.stopAtNextInt) : 0;
                v.resetRequired = Sda(ctx, f, sh.resetRequired);
                v.resetEndHi = Sda(ctx, f, sh.resetEndHi);
                v.resetEndLo = Sda(ctx, f, sh.resetEndLo);
                v.resetCoverCb = Sda(ctx, f, sh.resetCoverCb);
                v.waitingCover = Sda(ctx, f, sh.waitingCover);
                v.breaking = Sda(ctx, f, sh.breaking);
                v.nextCommand = Sda(ctx, f, sh.nextCommand);
                v.callback = Sda(ctx, f, sh.callback);
                v.systemTime = BlTarget(f + 4 * sh.time);
                v.cancelAlarm = BlTarget(f + 4 * sh.cancelAlarm);
                v.read = BlTarget(f + 4 * sh.read);
                v.seek = BlTarget(f + 4 * sh.seek);
                v.clearContext = BlTarget(f + 4 * sh.clearContext);
                v.setContext = BlTarget(f + 4 * sh.setContext);
                break;
            }
        if (v.state)
            LOG_INFO("native DVD: __DVDInterruptHandler natively (build {})", v.shape - kIrqShapes);
        else
            LOG_INFO("native DVD: __DVDInterruptHandler stays the game's");
    }
    if (!v.state)
    {
        PPC_ORIGINAL(__DVDInterruptHandler);
        return;
    }
    const uint32_t context = (uint32_t)ctx.r[4];
    // the handler's stack frame (744 or 752 bytes, as the library's): its exception context at +16
    const uint32_t sp = (uint32_t)ctx.r[1], frame = sp - v.shape->frame, exc = frame + 16;
    Write32(frame, sp);   // (the back chain)
    ctx.r[1] = frame;

    if (v.shape->cancelFirst) CallGame(ctx, base, v.cancelAlarm, v.block + 0x68);   // (the 2001-2002 SDKs: the timeout, always)
    if (v.shape->alarm2) CallGame(ctx, base, v.cancelAlarm, v.block + 0x90);        // (and the first SDK's second alarm)
    uint32_t cause = 0;   // 1 transfer done, 2 error, 4 cover closed, 8 break
    if (Read32(v.lastWasRead))
    {
        const uint64_t now = CallGame(ctx, base, v.systemTime);   // LastReadFinished
        Write32(v.finishedLo, (uint32_t)now);
        Write32(v.finishedHi, (uint32_t)(now >> 32));
        Write32(v.firstRead, 0);
        for (uint32_t i = 0; i < 12; i += 4)   // (the previous position = the current one)
            Write32(v.block + 0xB8 + i, Read32(v.block + 0xC4 + i));
        if (v.stopAtNextInt && Read32(v.stopAtNextInt) == 1) cause |= 8;
    }
    Write32(v.lastWasRead, 0);
    if (v.stopAtNextInt) Write32(v.stopAtNextInt, 0);

    // the status register: an interrupt counts where its mask bit (one below it) is set
    const uint32_t sr = DI_Read32(0x00), mask = sr & 0x2A, intr = (sr & 0x54) & (mask << 1);
    if (intr & 0x40) cause |= 8;   // break
    if (intr & 0x10) cause |= 1;   // transfer complete
    if (intr & 0x04) cause |= 2;   // error
    if (cause)
    {
        Write32(v.resetRequired, 0);
        if (!v.shape->cancelFirst) CallGame(ctx, base, v.cancelAlarm, v.block + 0x68);   // the timeout
    }
    DI_Write32(0x00, intr | mask);   // (acknowledged, the masks kept)

    // the cover register: right after a reset (200 ms), its interrupt is the reset's; with a
    // cover check waiting, a closed cover counts; else it is cleared
    bool afterReset = false;
    if (Read32(v.resetRequired))
    {
        const uint64_t now = CallGame(ctx, base, v.systemTime);
        const uint64_t end = ((uint64_t)Read32(v.resetEndHi) << 32) | Read32(v.resetEndLo);
        const uint32_t ms200 = (uint32_t)((((uint64_t)(Read32(0x800000F8) >> 2) * 0x10624DD3u) >> 32) >> 6) * 200;
        afterReset = (int64_t)(now - end) < (int64_t)ms200;
    }
    if (afterReset)
    {
        const uint32_t cvr = DI_Read32(0x04);
        if ((cvr & 4) & ((cvr << 1) & 4))
        {
            if (const uint32_t cb = Read32(v.resetCoverCb)) CallGame(ctx, base, cb, 4);
            Write32(v.resetCoverCb, 0);
        }
        DI_Write32(0x04, DI_Read32(0x04));
    }
    else if (Read32(v.waitingCover))
    {
        const uint32_t cvr = DI_Read32(0x04), cmask = cvr & 2, cintr = (cvr & 4) & ((cvr << 1) & 4);
        if (cintr & 4) cause |= 4;
        DI_Write32(0x04, cintr | cmask);
        Write32(v.waitingCover, 0);
    }
    else
        DI_Write32(0x04, 0);

    if ((cause & 8) && !Read32(v.breaking)) cause &= ~8u;   // (a break nobody asked for)
    if (cause & 1)
    {
        // the command list's next command (a read's second half, a seek): started, and that's all
        const uint32_t n = Read32(v.nextCommand), cmd = v.block + n * 20;
        const int32_t kind = (int32_t)Read32(cmd);
        if (kind == 1 || kind == 2)
        {
            Write32(v.nextCommand, n + 1);
            if (kind == 1)
                CallGame(ctx, base, v.read, Read32(cmd + 4), Read32(cmd + 8), Read32(cmd + 12), Read32(cmd + 16));
            else
                CallGame(ctx, base, v.seek, Read32(cmd + 12), Read32(cmd + 16));
            ctx.r[1] = sp;
            return;
        }
        Write32(v.block, 0xFFFFFFFF);   // (the list done)
        Write32(v.nextCommand, 0);
    }
    CallGame(ctx, base, v.clearContext, exc);
    CallGame(ctx, base, v.setContext, exc);
    if (cause)
    {
        const uint32_t cb = Read32(v.callback);
        Write32(v.callback, 0);
        if (cb) CallGame(ctx, base, cb, cause);
        Write32(v.breaking, 0);
    }
    CallGame(ctx, base, v.clearContext, exc);
    CallGame(ctx, base, v.setContext, context);
    ctx.r[1] = sp;
}

// BOOL DVDLowRead(void* addr, u32 length, u32 offset, DVDLowCallback callback): the length into the
// DI's length register, the current read noted (the block's Curr: +196 address, +200 length,
// +204 offset), then without the drive workaround (WorkAroundType 0) the command list emptied and
// Read; with it (1) on the first read DoJustRead. The workaround's other cases (a read near the
// last one: split, delayed by an alarm) run the game's code, as before (it is told apart before
// anything is written). One build in 25 GameCube games
PPC_OVERRIDE(DVDLowRead)
{
    static int state = -1;
    static uint32_t workAround, firstRead, nextCommand, block, read, justRead;
    PROGRAM_STATICS(state, workAround, firstRead, nextCommand, block, read, justRead);   // (game_addrs.h: per program)
    if (state < 0)
    {
        const uint32_t f = GameAddr(GA::DVDLowRead);
        state = f && !NoNative() && Matches(f, kLowRead, std::size(kLowRead));
        if (state)
        {
            workAround = Sda(ctx, f, 17);
            firstRead = Sda(ctx, f, 33);
            nextCommand = Sda(ctx, f, 24);
            block = LisAddi(f, 7, 8);
            read = BlTarget(f + 4 * 28);
            justRead = BlTarget(f + 4 * 40);
        }
        LOG_INFO("native DVD: DVDLowRead {}", state ? "natively" : "stays the game's");
    }
    const uint32_t type = state ? Read32(workAround) : 2;
    if (!(type == 0 || (type == 1 && Read32(firstRead))))
    {
        PPC_ORIGINAL(DVDLowRead);
        return;
    }
    const uint32_t addr = (uint32_t)ctx.r[3], length = (uint32_t)ctx.r[4], offset = (uint32_t)ctx.r[5],
                   callback = (uint32_t)ctx.r[6];
    DI_Write32(0x18, length);
    Write32(block + 196, addr);
    Write32(block + 200, length);
    Write32(block + 204, offset);
    const uint32_t sp = (uint32_t)ctx.r[1];
    Write32(sp - 64, sp);
    ctx.r[1] = sp - 64;   // (a frame of the library's size for the calls)
    if (type == 0)
    {
        Write32(block, 0xFFFFFFFF);   // (the command list: empty)
        Write32(nextCommand, 0);
        CallGame(ctx, base, read, addr, length, offset, callback);
    }
    else
        CallGame(ctx, base, justRead, addr, length, offset, callback);
    ctx.r[1] = sp;
    ctx.r[3] = 1;
}

// ---- dvd.c's stateBusy, its disc reads natively: the command block's next piece read with
// DVDLowRead (native too). The library's state machine runs stateBusy for every command it
// issues; for a read (DVD_COMMAND_READ / BSREAD) it touches the cover register
// (__DIRegs[1] = __DIRegs[1]), works out the piece (at most 0x80000 bytes of what is left;
// Luigi's Mansion's 0x600000) and starts it with cbForStateBusy to call back. Rebel Strike
// streams its data that way (some 400 reads a second). The streaming audio's status requests
// (commands 9-12, which Star Fox Adventures and Rebel Strike make every few frames) are native
// too: the same touch, then DVDLowRequestAudioStatus. The other commands (disc ID, seeks,
// audio, inquiry, ...) run the game's code: their cases are told apart through the library's
// jump table before anything is done. Three builds, checked word for word: the 2003-2005
// SDK's (200 words; a zero-length read goes straight to its callback, which stays the game's),
// Thousand-Year Door's (208 words: a 17th command) and the 2001-2002 SDKs' (176 words: Melee,
// Luigi's Mansion).
namespace {
const uint32_t kStateBusy[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3C800000, 0xFFFF0000 }, { 0x90010004, ~0u }, { 0x38040000, 0xFFFF0000 }, { 0x7C671B78, ~0u },
    { 0x9421FFF8, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x80030008, ~0u }, { 0x2800000F, ~0u }, { 0x418102D4, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 }, { 0x5400103A, ~0u }, { 0x7C03002E, ~0u }, { 0x7C0903A6, ~0u },
    { 0x4E800420, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 },
    { 0x90050004, ~0u }, { 0x38000020, ~0u }, { 0x38830000, 0xFFFF0000 }, { 0x9007001C, ~0u }, { 0x80670018, ~0u },
    { 0x48000001, kBl }, { 0x480002A8, ~0u }, { 0x80070014, ~0u }, { 0x28000000, ~0u }, { 0x4082003C, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x808D0000, 0xFFFF0000 }, { 0x38030000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 }, { 0x38000000, ~0u },
    { 0x9004000C, ~0u }, { 0x81840028, ~0u }, { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x7D8803A6, ~0u },
    { 0x38600000, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x48000264, ~0u }, { 0x3C60CC00, ~0u },
    { 0x38636000, ~0u }, { 0x80030004, ~0u }, { 0x3C800000, 0xFFFF0000 }, { 0x90030004, ~0u }, { 0x80670020, ~0u },
    { 0x80070014, ~0u }, { 0x7C030050, ~0u }, { 0x7C002040, ~0u }, { 0x40810008, ~0u }, { 0x48000008, ~0u },
    { 0x7C040378, ~0u }, { 0x9087001C, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x38C30000, 0xFFFF0000 }, { 0x80A70020, ~0u },
    { 0x80670018, ~0u }, { 0x80070010, ~0u }, { 0x7C632A14, ~0u }, { 0x8087001C, ~0u }, { 0x7CA02A14, ~0u },
    { 0x48000001, kBl }, { 0x48000208, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38A36000, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x90050004, ~0u }, { 0x38830000, 0xFFFF0000 }, { 0x80670010, ~0u }, { 0x48000001, kBl },
    { 0x480001E4, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x480001D4, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x480001C4, ~0u }, { 0x3C60CC00, ~0u },
    { 0x38636000, ~0u }, { 0x80030004, ~0u }, { 0x90030004, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u },
    { 0x41820024, ~0u }, { 0x80AD0000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x9005001C, ~0u },
    { 0x38830000, 0xFFFF0000 }, { 0x38600000, ~0u }, { 0x48000001, kBl }, { 0x48000188, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x38000001, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x9004001C, ~0u }, { 0x38C30000, 0xFFFF0000 }, { 0x38600000, ~0u },
    { 0x80870014, ~0u }, { 0x80A70010, ~0u }, { 0x48000001, kBl }, { 0x48000160, ~0u }, { 0x3C60CC00, ~0u },
    { 0x80036004, ~0u }, { 0x38836000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90040004, ~0u }, { 0x38C30000, 0xFFFF0000 },
    { 0x3C600001, ~0u }, { 0x38800000, ~0u }, { 0x38A00000, ~0u }, { 0x48000001, kBl }, { 0x48000134, ~0u },
    { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38836000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90040004, ~0u },
    { 0x38000001, ~0u }, { 0x38C30000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 }, { 0x38600000, ~0u }, { 0x38800000, ~0u },
    { 0x38A00000, ~0u }, { 0x48000001, kBl }, { 0x48000100, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u },
    { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90050004, ~0u }, { 0x38830000, 0xFFFF0000 }, { 0x38600000, ~0u },
    { 0x48000001, kBl }, { 0x480000DC, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38A36000, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x90050004, ~0u }, { 0x38830000, 0xFFFF0000 }, { 0x3C600001, ~0u }, { 0x48000001, kBl },
    { 0x480000B8, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 },
    { 0x90050004, ~0u }, { 0x38830000, 0xFFFF0000 }, { 0x3C600002, ~0u }, { 0x48000001, kBl }, { 0x48000094, ~0u },
    { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90050004, ~0u },
    { 0x38830000, 0xFFFF0000 }, { 0x3C600003, ~0u }, { 0x48000001, kBl }, { 0x48000070, ~0u }, { 0x3C60CC00, ~0u },
    { 0x80036004, ~0u }, { 0x38836000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90040004, ~0u }, { 0x38A30000, 0xFFFF0000 },
    { 0x80670010, ~0u }, { 0x80870014, ~0u }, { 0x48000001, kBl }, { 0x48000048, ~0u }, { 0x3C60CC00, ~0u },
    { 0x80036004, ~0u }, { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90050004, ~0u }, { 0x38000020, ~0u },
    { 0x38830000, 0xFFFF0000 }, { 0x9007001C, ~0u }, { 0x80670018, ~0u }, { 0x48000001, kBl }, { 0x4800001C, ~0u },
    { 0x818D0000, 0xFFFF0000 }, { 0x3C600000, 0xFFFF0000 }, { 0x38830000, 0xFFFF0000 }, { 0x7D8803A6, ~0u }, { 0x38670000, ~0u },
    { 0x4E800021, ~0u }, { 0x8001000C, ~0u }, { 0x38210008, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kStateBusyEarly[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3C800000, 0xFFFF0000 }, { 0x90010004, ~0u }, { 0x38040000, 0xFFFF0000 }, { 0x7C671B78, ~0u },
    { 0x9421FFF8, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x80030008, ~0u }, { 0x2800000F, ~0u }, { 0x4181028C, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 }, { 0x5400103A, ~0u }, { 0x7C03002E, ~0u }, { 0x7C0903A6, ~0u },
    { 0x4E800420, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 },
    { 0x90050004, ~0u }, { 0x38000020, ~0u }, { 0x38830000, 0xFFFF0000 }, { 0x9007001C, ~0u }, { 0x80670018, ~0u },
    { 0x48000001, kBl }, { 0x48000248, ~0u }, { 0x3C60CC00, ~0u }, { 0x38636000, ~0u }, { 0x80030004, ~0u },
    { 0x3C800000, 0xFFFF0000 }, { 0x90030004, ~0u }, { 0x80670020, ~0u }, { 0x80070014, ~0u }, { 0x7C030050, ~0u },
    { 0x7C002040, ~0u }, { 0x40810008, ~0u }, { 0x48000008, ~0u }, { 0x7C040378, ~0u }, { 0x9087001C, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x38C30000, 0xFFFF0000 }, { 0x80A70020, ~0u }, { 0x80670018, ~0u }, { 0x80070010, ~0u },
    { 0x7C632A14, ~0u }, { 0x8087001C, ~0u }, { 0x7CA02A14, ~0u }, { 0x48000001, kBl }, { 0x480001EC, ~0u },
    { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90050004, ~0u },
    { 0x38830000, 0xFFFF0000 }, { 0x80670010, ~0u }, { 0x48000001, kBl }, { 0x480001C8, ~0u }, { 0x3C600000, 0xFFFF0000 },
    { 0x38630000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x480001B8, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 },
    { 0x48000001, kBl }, { 0x480001A8, ~0u }, { 0x3C60CC00, ~0u }, { 0x38636000, ~0u }, { 0x80030004, ~0u },
    { 0x90030004, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x41820024, ~0u }, { 0x80AD0000, 0xFFFF0000 },
    { 0x38000000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x9005001C, ~0u }, { 0x38830000, 0xFFFF0000 }, { 0x38600000, ~0u },
    { 0x48000001, kBl }, { 0x4800016C, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x38000001, ~0u }, { 0x3C600000, 0xFFFF0000 },
    { 0x9004001C, ~0u }, { 0x38C30000, 0xFFFF0000 }, { 0x38600000, ~0u }, { 0x80870014, ~0u }, { 0x80A70010, ~0u },
    { 0x48000001, kBl }, { 0x48000144, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38836000, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x90040004, ~0u }, { 0x38C30000, 0xFFFF0000 }, { 0x3C600001, ~0u }, { 0x38800000, ~0u },
    { 0x38A00000, ~0u }, { 0x48000001, kBl }, { 0x48000118, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u },
    { 0x38836000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90040004, ~0u }, { 0x38000001, ~0u }, { 0x38C30000, 0xFFFF0000 },
    { 0x900D0000, 0xFFFF0000 }, { 0x38600000, ~0u }, { 0x38800000, ~0u }, { 0x38A00000, ~0u }, { 0x48000001, kBl },
    { 0x480000E4, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 },
    { 0x90050004, ~0u }, { 0x38830000, 0xFFFF0000 }, { 0x38600000, ~0u }, { 0x48000001, kBl }, { 0x480000C0, ~0u },
    { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90050004, ~0u },
    { 0x38830000, 0xFFFF0000 }, { 0x3C600001, ~0u }, { 0x48000001, kBl }, { 0x4800009C, ~0u }, { 0x3C60CC00, ~0u },
    { 0x80036004, ~0u }, { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90050004, ~0u }, { 0x38830000, 0xFFFF0000 },
    { 0x3C600002, ~0u }, { 0x48000001, kBl }, { 0x48000078, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u },
    { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90050004, ~0u }, { 0x38830000, 0xFFFF0000 }, { 0x3C600003, ~0u },
    { 0x48000001, kBl }, { 0x48000054, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38836000, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x90040004, ~0u }, { 0x38A30000, 0xFFFF0000 }, { 0x80670010, ~0u }, { 0x80870014, ~0u },
    { 0x48000001, kBl }, { 0x4800002C, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38A36000, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x90050004, ~0u }, { 0x38000020, ~0u }, { 0x38830000, 0xFFFF0000 }, { 0x9007001C, ~0u },
    { 0x80670018, ~0u }, { 0x48000001, kBl }, { 0x8001000C, ~0u }, { 0x38210008, ~0u }, { 0x7C0803A6, ~0u },
    { 0x4E800020, ~0u } };

// The 2004-2005 SDK's (Thousand-Year Door): one more command (17 cases), the same otherwise
const uint32_t kStateBusy17[][2] = {
    { 0x7C0802A6, ~0u }, { 0x3C800000, 0xFFFF0000 }, { 0x90010004, ~0u }, { 0x38040000, 0xFFFF0000 }, { 0x7C671B78, ~0u },
    { 0x9421FFF8, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x80030008, ~0u }, { 0x28000010, ~0u }, { 0x418102F4, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 }, { 0x5400103A, ~0u }, { 0x7C03002E, ~0u }, { 0x7C0903A6, ~0u },
    { 0x4E800420, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 },
    { 0x90050004, ~0u }, { 0x38000020, ~0u }, { 0x38830000, 0xFFFF0000 }, { 0x9007001C, ~0u }, { 0x80670018, ~0u },
    { 0x48000001, kBl }, { 0x480002C8, ~0u }, { 0x80070014, ~0u }, { 0x28000000, ~0u }, { 0x4082003C, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x808D0000, 0xFFFF0000 }, { 0x38030000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 }, { 0x38000000, ~0u },
    { 0x9004000C, ~0u }, { 0x81840028, ~0u }, { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x7D8803A6, ~0u },
    { 0x38600000, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x48000284, ~0u }, { 0x3C60CC00, ~0u },
    { 0x38636000, ~0u }, { 0x80030004, ~0u }, { 0x3C800000, 0xFFFF0000 }, { 0x90030004, ~0u }, { 0x80670020, ~0u },
    { 0x80070014, ~0u }, { 0x7C030050, ~0u }, { 0x7C002040, ~0u }, { 0x40810008, ~0u }, { 0x48000008, ~0u },
    { 0x7C040378, ~0u }, { 0x9087001C, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x38C30000, 0xFFFF0000 }, { 0x80A70020, ~0u },
    { 0x80670018, ~0u }, { 0x80070010, ~0u }, { 0x7C632A14, ~0u }, { 0x8087001C, ~0u }, { 0x7CA02A14, ~0u },
    { 0x48000001, kBl }, { 0x48000228, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38A36000, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x90050004, ~0u }, { 0x38830000, 0xFFFF0000 }, { 0x80670010, ~0u }, { 0x48000001, kBl },
    { 0x48000204, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x480001F4, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x480001E4, ~0u }, { 0x3C60CC00, ~0u },
    { 0x38636000, ~0u }, { 0x80030004, ~0u }, { 0x90030004, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u },
    { 0x41820024, ~0u }, { 0x80AD0000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x9005001C, ~0u },
    { 0x38830000, 0xFFFF0000 }, { 0x38600000, ~0u }, { 0x48000001, kBl }, { 0x480001A8, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x38000001, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x9004001C, ~0u }, { 0x38C30000, 0xFFFF0000 }, { 0x38600000, ~0u },
    { 0x80870014, ~0u }, { 0x80A70010, ~0u }, { 0x48000001, kBl }, { 0x48000180, ~0u }, { 0x3C60CC00, ~0u },
    { 0x80036004, ~0u }, { 0x38836000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90040004, ~0u }, { 0x38C30000, 0xFFFF0000 },
    { 0x3C600001, ~0u }, { 0x38800000, ~0u }, { 0x38A00000, ~0u }, { 0x48000001, kBl }, { 0x48000154, ~0u },
    { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38836000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90040004, ~0u },
    { 0x38000001, ~0u }, { 0x38C30000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 }, { 0x38600000, ~0u }, { 0x38800000, ~0u },
    { 0x38A00000, ~0u }, { 0x48000001, kBl }, { 0x48000120, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u },
    { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90050004, ~0u }, { 0x38830000, 0xFFFF0000 }, { 0x38600000, ~0u },
    { 0x48000001, kBl }, { 0x480000FC, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38A36000, ~0u },
    { 0x3C600000, 0xFFFF0000 }, { 0x90050004, ~0u }, { 0x38830000, 0xFFFF0000 }, { 0x3C600001, ~0u }, { 0x48000001, kBl },
    { 0x480000D8, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 },
    { 0x90050004, ~0u }, { 0x38830000, 0xFFFF0000 }, { 0x3C600002, ~0u }, { 0x48000001, kBl }, { 0x480000B4, ~0u },
    { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90050004, ~0u },
    { 0x38830000, 0xFFFF0000 }, { 0x3C600003, ~0u }, { 0x48000001, kBl }, { 0x48000090, ~0u }, { 0x3C60CC00, ~0u },
    { 0x80036004, ~0u }, { 0x38836000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90040004, ~0u }, { 0x38A30000, 0xFFFF0000 },
    { 0x80670010, ~0u }, { 0x80870014, ~0u }, { 0x48000001, kBl }, { 0x48000068, ~0u }, { 0x3C60CC00, ~0u },
    { 0x80036004, ~0u }, { 0x38A36000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90050004, ~0u }, { 0x38000020, ~0u },
    { 0x38830000, 0xFFFF0000 }, { 0x9007001C, ~0u }, { 0x80670018, ~0u }, { 0x48000001, kBl }, { 0x4800003C, ~0u },
    { 0x3C60CC00, ~0u }, { 0x80036004, ~0u }, { 0x38836000, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90040004, ~0u },
    { 0x38630000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x4800001C, ~0u }, { 0x818D0000, 0xFFFF0000 }, { 0x3C600000, 0xFFFF0000 },
    { 0x38830000, 0xFFFF0000 }, { 0x7D8803A6, ~0u }, { 0x38670000, ~0u }, { 0x4E800021, ~0u }, { 0x8001000C, ~0u },
    { 0x38210008, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };

struct BusyBuild
{
    const uint32_t (*table)[2];
    uint32_t n;
    uint16_t readAt;          // the read commands' case (the jump table's target for 1 and 4)
    bool zeroCheck;           // (the case first checks for a zero length)
    uint16_t cbHi, cbLo;      // cbForStateBusy's lis/addi in that case
    uint16_t lowRead;         // its DVDLowRead call
    uint16_t chunkAt;         // the lis of the largest piece (0x80000; Luigi's Mansion's 0x600000)
};
const BusyBuild kBusyBuilds[] = {
    { kStateBusy, (uint32_t)std::size(kStateBusy), 27, true, 57, 58, 65, 47 },
    { kStateBusyEarly, (uint32_t)std::size(kStateBusyEarly), 27, false, 40, 41, 48, 30 },
    { kStateBusy17, (uint32_t)std::size(kStateBusy17), 27, true, 57, 58, 65, 47 },
};

struct
{
    int state = -1;
    const BusyBuild* build = nullptr;
    uint32_t at = 0, self = 0, lastState = 0, jumpTable = 0, cb = 0, lowRead = 0, chunk = 0x80000, cases = 16;
} s_busy;
} // namespace

// A field of a DVD command block where it can be read or written: the block may be in a paging
// game's virtual memory (Rebel Strike's at 7F812E04), and then the field is where its page table
// maps it, as its own code would see it (ppc_mmu_translate, its page-fault handler filling a page
// not in yet); 0: unreachable here
uint32_t BlockField(PPCContext& ctx, uint8_t* base, uint32_t block, uint32_t off, bool write)
{
    if ((block >> 28) == 0x8 || (block >> 28) == 0xC) return block + off;
    return g_mmuGame ? ppc_mmu_translate(ctx, base, block + off, write ? 1 : 0) : 0u;
}

// Whether a case of stateBusy at t is one of the audio status ones, the same 9 words in every
// build: lis r3,0xCC00; lwz r0,0x6004(r3); addi rX,r3,0x6000; lis r3,cb@ha; stw r0,4(rX);
// addi r4,r3,cb@l; li r3,0 / lis r3,N (the subcommand); bl DVDLowRequestAudioStatus; b out
bool AudioStatusCase(uint32_t t, uint32_t& subcmd, uint32_t& cb)
{
    const uint32_t audio = GameAddr(GA::DVDLowRequestAudioStatus);
    if (!audio) return false;
    const uint32_t w2 = Read32(t + 8), w4 = Read32(t + 16), w6 = Read32(t + 24);
    if (Read32(t) != 0x3C60CC00 || Read32(t + 4) != 0x80036004 || (w2 != 0x38A36000 && w2 != 0x38836000) ||
        (Read32(t + 12) & 0xFFFF0000) != 0x3C600000 || (w4 != 0x90050004 && w4 != 0x90040004) ||
        (Read32(t + 20) & 0xFFFF0000) != 0x38830000 || (Read32(t + 32) & 0xFC000003) != 0x48000000 ||
        BlTarget(t + 28) != audio)
        return false;
    if (w6 == 0x38600000) subcmd = 0;
    else if ((w6 & 0xFFFF0000) == 0x3C600000 && (w6 & 0xFFFF) <= 3) subcmd = (w6 & 0xFFFF) << 16;
    else return false;
    cb = (Read32(t + 12) << 16) + (uint32_t)(int16_t)(Read32(t + 20) & 0xFFFF);
    return true;
}

// static void stateBusy(DVDCommandBlock* block)
PPC_OVERRIDE(stateBusy)
{
    auto& v = s_busy;
    if (v.state < 0)
    {
        v.state = 0;
        const uint32_t f = GameAddr(GA::stateBusy);
        for (const BusyBuild& b : kBusyBuilds)
            if (f && !NoNative() && Matches(f, b.table, b.n))
            {
                v.build = &b;
                v.at = f;
                v.self = LisAddi(f, 1, 3);         // (LastState = stateBusy)
                v.lastState = Sda(ctx, f, 6);
                v.jumpTable = LisAddi(f, 10, 11);
                v.cb = LisAddi(f, b.cbHi, b.cbLo);
                v.lowRead = BlTarget(f + 4 * b.lowRead);
                v.chunk = (Read32(f + 4 * b.chunkAt) & 0xFFFF) << 16;
                v.cases = (Read32(f + 4 * 8) & 0xFFFF) + 1;   // (cmplwi r0,N: the jump table's last case)
                v.state = 1;
                break;
            }
        LOG_INFO("native DVD: stateBusy's reads {}", v.state ? "natively" : "stay the game's");
    }
    if (!v.state)   // (not a build we know, or RECOMP_NO_NATIVE_DVD: the game's own; v.build is unset)
    {
        PPC_ORIGINAL(stateBusy);
        return;
    }
    const uint32_t block = (uint32_t)ctx.r[3];
    auto at = [&](uint32_t off, bool write) { return BlockField(ctx, base, block, off, write); };
    const uint32_t cmdAt = at(8, false);
    const uint32_t cmd = cmdAt ? Read32(cmdAt) : 99;
    const uint32_t target = cmd < v.cases ? Read32(v.jumpTable + 4 * cmd) : 0;
    uint32_t subcmd = 0, audioCb = 0;
    if (target && target != v.at + 4 * v.build->readAt && AudioStatusCase(target, subcmd, audioCb))
    {
        // the streaming audio's status (commands 9-12): the cover register touched, then
        // DVDLowRequestAudioStatus(subcmd, cbForStateBusy) (native too)
        Write32(v.lastState, v.self);
        DI_Write32(0x04, DI_Read32(0x04));
        const uint32_t sp = (uint32_t)ctx.r[1];
        Write32(sp - 8, sp);
        ctx.r[1] = sp - 8;
        CallGame(ctx, base, GameAddr(GA::DVDLowRequestAudioStatus), subcmd, audioCb);
        ctx.r[1] = sp;
        return;
    }
    if (target != v.at + 4 * v.build->readAt || (v.build->zeroCheck && Read32(at(20, false)) == 0))
    {
        static int told = 0;   // (the first few commands left to the game's code, for checking)
        PROGRAM_STATICS(told);   // (game_addrs.h: told again in another program)
        if (told < 4)
        {
            told++;
            LOG_INFO("native DVD: stateBusy: command {} (block {:08x}) runs the game's code", cmd, block);
        }
        PPC_ORIGINAL(stateBusy);
        return;
    }
    Write32(v.lastState, v.self);
    DI_Write32(0x04, DI_Read32(0x04));   // (the cover register written back: its interrupt bits acknowledged)
    const uint32_t done = Read32(at(32, false)), left = Read32(at(20, false)) - done;
    const uint32_t size = left > v.chunk ? v.chunk : left;
    Write32(at(28, true), size);
    const uint32_t sp = (uint32_t)ctx.r[1];
    Write32(sp - 8, sp);
    ctx.r[1] = sp - 8;   // (the library's frame for the call)
    const uint32_t addr = Read32(at(24, false)), offset = Read32(at(16, false));
    CallGame(ctx, base, v.lowRead, addr + done, size, offset + done, v.cb);
    ctx.r[1] = sp;
}

// ---- DVDLowRequestAudioStatus(u32 subcmd, DVDLowCallback cb) (dvdlow.c): the streaming audio's
// status asked of the drive (command 0xE2, subcmd: error, play address, start, length), its
// callback kept, a 10 s timeout alarm set (OSCreateAlarm / OSSetAlarm, the game's own). Games
// that stream their music from the disc (Star Fox Adventures, Rebel Strike) ask it every
// few frames. Two builds (21 and 3 games, the second's epilogue scheduled otherwise), checked
// word for word: Callback and StopAtNextInt in small data (words 6, 9), the alarm and its
// handler by lis/addi (11/14, 22/23)
namespace {
const uint32_t kAudioStatus0[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x38000000, ~0u }, { 0x9421FFE8, ~0u }, { 0x93E10014, ~0u },
    { 0x93C10010, ~0u }, { 0x908D0000, 0xFFFF0000 }, { 0x3C80CC00, ~0u }, { 0x38846000, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x6460E200, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90040008, ~0u }, { 0x38000001, ~0u }, { 0x3BE30000, 0xFFFF0000 },
    { 0x9004001C, ~0u }, { 0x3C808000, ~0u }, { 0x387F0000, ~0u }, { 0x800400F8, ~0u }, { 0x5400F0BE, ~0u },
    { 0x1FC0000A, ~0u }, { 0x48000001, kBl }, { 0x3C600000, 0xFFFF0000 }, { 0x38E30000, 0xFFFF0000 }, { 0x387F0000, ~0u },
    { 0x38DE0000, ~0u }, { 0x38A00000, ~0u }, { 0x48000001, kBl }, { 0x8001001C, ~0u }, { 0x38600001, ~0u },
    { 0x83E10014, ~0u }, { 0x83C10010, ~0u }, { 0x38210018, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
const uint32_t kAudioStatus1[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x38000000, ~0u }, { 0x9421FFE8, ~0u }, { 0x93E10014, ~0u },
    { 0x93C10010, ~0u }, { 0x908D0000, 0xFFFF0000 }, { 0x3C80CC00, ~0u }, { 0x38846000, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x6460E200, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90040008, ~0u }, { 0x38000001, ~0u }, { 0x3BE30000, 0xFFFF0000 },
    { 0x9004001C, ~0u }, { 0x3C808000, ~0u }, { 0x387F0000, ~0u }, { 0x800400F8, ~0u }, { 0x5400F0BE, ~0u },
    { 0x1FC0000A, ~0u }, { 0x48000001, kBl }, { 0x3C600000, 0xFFFF0000 }, { 0x38E30000, 0xFFFF0000 }, { 0x387F0000, ~0u },
    { 0x38DE0000, ~0u }, { 0x38A00000, ~0u }, { 0x48000001, kBl }, { 0x8001001C, ~0u }, { 0x38600001, ~0u },
    { 0x83E10014, ~0u }, { 0x83C10010, ~0u }, { 0x7C0803A6, ~0u }, { 0x38210018, ~0u }, { 0x4E800020, ~0u } };

struct
{
    int state = -1;
    uint32_t callback = 0, stopAtNext = 0, alarm = 0, handler = 0, create = 0, set = 0;
} s_audio;
} // namespace

PPC_OVERRIDE(DVDLowRequestAudioStatus)
{
    auto& v = s_audio;
    if (v.state < 0)
    {
        v.state = 0;
        const uint32_t f = GameAddr(GA::DVDLowRequestAudioStatus);
        if (f && !NoNative() && (Matches(f, kAudioStatus0, std::size(kAudioStatus0)) ||
                                 Matches(f, kAudioStatus1, std::size(kAudioStatus1))))
        {
            v.callback = Sda(ctx, f, 6);
            v.stopAtNext = Sda(ctx, f, 9);
            v.alarm = LisAddi(f, 11, 14);
            v.handler = LisAddi(f, 22, 23);
            v.create = BlTarget(f + 4 * 21);
            v.set = BlTarget(f + 4 * 27);
            v.state = 1;
        }
        LOG_INFO("native DVD: DVDLowRequestAudioStatus {}", v.state ? "natively" : "stays the game's");
    }
    if (!v.state)
    {
        PPC_ORIGINAL(DVDLowRequestAudioStatus);
        return;
    }
    const uint32_t subcmd = (uint32_t)ctx.r[3], cb = (uint32_t)ctx.r[4];
    Write32(v.callback, cb);
    Write32(v.stopAtNext, 0);
    DI_Write32(0x08, 0xE2000000u | subcmd);   // (the command: audio status)
    DI_Write32(0x1C, 1);                      // (started, no DMA)
    const uint32_t sp = (uint32_t)ctx.r[1];
    Write32(sp - 24, sp);
    ctx.r[1] = sp - 24;   // (the library's frame for the calls)
    CallGame(ctx, base, v.create, v.alarm);
    const uint32_t ticks = (Read32(0x800000F8) >> 2) * 10;   // (10 s: the bus clock / 4 ticks a second)
    CallGame(ctx, base, v.set, v.alarm, 0, 0, ticks, v.handler);   // (OSTime in r5:r6, r4 skipped)
    ctx.r[1] = sp;
    ctx.r[3] = 1;
}

// ---- dvd.c's cbForStateBusy, its common cases natively: the callback the DI interrupt handler
// calls when a command issued by stateBusy ends. For a transfer that ended well (intType 1, no
// cancel pending) of a read (commands 1, 4, 5, 14, or the one the library keeps in small data)
// it adds what the piece moved (its size less the DI's length register, what is left) to the
// block's transferred count, then either issues the next piece (stateBusy, native) or ends the
// block (executing = the library's dummy block, state 0, the block's callback with the count,
// then stateReady for the next command). For the streaming audio's status (commands 9-12) the
// result is the DI's immediate register (times 4 for the play / start address, 10 and 11), and
// the block ends the same way with it. Everything else (errors, timeouts, cancels, disc change,
// other commands) runs the game's code: told apart before anything is read or written.
// Three builds, checked word for word (below); static and unnamed: tools/sdk_libs.py EXACT.
// Rebel Strike makes some 400 of these a second; the 2003-2005 SDK's build (398 words):
namespace {
const uint32_t kCbBusy[][2] = {
    { 0x7C0802A6, ~0u }, { 0x28030010, ~0u }, { 0x90010004, ~0u }, { 0x3C800000, 0xFFFF0000 }, { 0x9421FFE8, ~0u },
    { 0x93E10014, ~0u }, { 0x3BE40000, 0xFFFF0000 }, { 0x93C10010, ~0u }, { 0x4082002C, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x3800FFFF, ~0u }, { 0x3C600123, ~0u }, { 0x9004000C, ~0u }, { 0x38634568, ~0u }, { 0x48000001, kBl },
    { 0x48000001, kBl }, { 0x38600000, ~0u }, { 0x48000001, kBl }, { 0x480005D8, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x28000003, ~0u }, { 0x41820010, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2800000F, ~0u }, { 0x408200EC, ~0u },
    { 0x546007BD, ~0u }, { 0x4182002C, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x3800FFFF, ~0u }, { 0x3C600123, ~0u },
    { 0x9004000C, ~0u }, { 0x38634567, ~0u }, { 0x48000001, kBl }, { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 },
    { 0x48000001, kBl }, { 0x48000590, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x800D0000, 0xFFFF0000 },
    { 0x2800000F, ~0u }, { 0x4082000C, ~0u }, { 0x38000001, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x800D0000, 0xFFFF0000 },
    { 0x28000000, ~0u }, { 0x4182006C, ~0u }, { 0x38000007, ~0u }, { 0x83CD0000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 },
    { 0x387F0040, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x3800000A, ~0u }, { 0x906D0000, 0xFFFF0000 },
    { 0x901E000C, ~0u }, { 0x819E0028, ~0u }, { 0x280C0000, ~0u }, { 0x41820014, ~0u }, { 0x7D8803A6, ~0u },
    { 0x389E0000, ~0u }, { 0x3860FFFD, ~0u }, { 0x4E800021, ~0u }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u },
    { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u }, { 0x38600000, ~0u }, { 0x4E800021, ~0u },
    { 0x48000001, kBl }, { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u },
    { 0x408204F4, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x38000007, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x9004000C, ~0u },
    { 0x38630000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x480004D8, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x28040001, ~0u },
    { 0x41820018, ~0u }, { 0x3804FFFC, ~0u }, { 0x28000001, ~0u }, { 0x4081000C, ~0u }, { 0x2804000E, ~0u },
    { 0x4082000C, ~0u }, { 0x38000001, ~0u }, { 0x4800001C, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x7C040040, ~0u },
    { 0x4082000C, ~0u }, { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u },
    { 0x41820028, ~0u }, { 0x80CD0000, 0xFFFF0000 }, { 0x3C80CC00, ~0u }, { 0x38846000, ~0u }, { 0x80840018, ~0u },
    { 0x8006001C, ~0u }, { 0x80A60020, ~0u }, { 0x7C040050, ~0u }, { 0x7C050214, ~0u }, { 0x90060020, ~0u },
    { 0x54600739, ~0u }, { 0x41820060, ~0u }, { 0x83CD0000, 0xFFFF0000 }, { 0x387F0040, ~0u }, { 0x38000000, ~0u },
    { 0x900D0000, 0xFFFF0000 }, { 0x3800000A, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x901E000C, ~0u }, { 0x819E0028, ~0u },
    { 0x280C0000, ~0u }, { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u }, { 0x3860FFFD, ~0u },
    { 0x4E800021, ~0u }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u }, { 0x41820014, ~0u }, { 0x7D8803A6, ~0u },
    { 0x389E0000, ~0u }, { 0x38600000, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x48000408, ~0u },
    { 0x546007FF, ~0u }, { 0x418202D0, ~0u }, { 0x38800000, ~0u }, { 0x908D0000, 0xFFFF0000 }, { 0x800D0000, 0xFFFF0000 },
    { 0x28000000, ~0u }, { 0x41820060, ~0u }, { 0x908D0000, 0xFFFF0000 }, { 0x387F0040, ~0u }, { 0x83CD0000, 0xFFFF0000 },
    { 0x3800000A, ~0u }, { 0x908D0000, 0xFFFF0000 }, { 0x906D0000, 0xFFFF0000 }, { 0x901E000C, ~0u }, { 0x819E0028, ~0u },
    { 0x280C0000, ~0u }, { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u }, { 0x3860FFFD, ~0u },
    { 0x4E800021, ~0u }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u }, { 0x41820014, ~0u }, { 0x7D8803A6, ~0u },
    { 0x389E0000, ~0u }, { 0x38600000, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x38800001, ~0u },
    { 0x2C040000, ~0u }, { 0x40820388, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x28030001, ~0u }, { 0x41820018, ~0u },
    { 0x3803FFFC, ~0u }, { 0x28000001, ~0u }, { 0x4081000C, ~0u }, { 0x2803000E, ~0u }, { 0x4082000C, ~0u },
    { 0x38000001, ~0u }, { 0x4800001C, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x7C030040, ~0u }, { 0x4082000C, ~0u },
    { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u }, { 0x41820054, ~0u },
    { 0x806D0000, 0xFFFF0000 }, { 0x80830020, ~0u }, { 0x80030014, ~0u }, { 0x7C040040, ~0u }, { 0x4182000C, ~0u },
    { 0x48000001, kBl }, { 0x48000324, ~0u }, { 0x381F0040, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x38000000, ~0u },
    { 0x38830000, ~0u }, { 0x9003000C, ~0u }, { 0x81830028, ~0u }, { 0x280C0000, ~0u }, { 0x41820010, ~0u },
    { 0x80640020, ~0u }, { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x480002F0, ~0u },
    { 0x808D0000, 0xFFFF0000 }, { 0x3804FFF7, ~0u }, { 0x28000003, ~0u }, { 0x4181000C, ~0u }, { 0x38000001, ~0u },
    { 0x48000048, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x84030000, 0xFFFF0000 }, { 0x7C040040, ~0u }, { 0x4082000C, ~0u },
    { 0x38000001, ~0u }, { 0x48000030, ~0u }, { 0x84030000, 0xFFFF0000 }, { 0x7C040040, ~0u }, { 0x4082000C, ~0u },
    { 0x38000001, ~0u }, { 0x4800001C, ~0u }, { 0x80030000, 0xFFFF0000 }, { 0x7C040040, ~0u }, { 0x4082000C, ~0u },
    { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u }, { 0x41820068, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x2800000B, ~0u }, { 0x41820010, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2800000A, ~0u },
    { 0x40820014, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036020, ~0u }, { 0x5403103A, ~0u }, { 0x48000010, ~0u },
    { 0x3C60CC00, ~0u }, { 0x38636000, ~0u }, { 0x80630020, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x38BF0040, ~0u },
    { 0x38000000, ~0u }, { 0x90AD0000, 0xFFFF0000 }, { 0x9004000C, ~0u }, { 0x81840028, ~0u }, { 0x280C0000, ~0u },
    { 0x4182000C, ~0u }, { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x48000228, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x28000006, ~0u }, { 0x408200B8, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x38A4001C, ~0u },
    { 0x8004001C, ~0u }, { 0x28000000, ~0u }, { 0x40820074, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036020, ~0u },
    { 0x540007FF, ~0u }, { 0x41820034, ~0u }, { 0x381F0040, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x38000009, ~0u },
    { 0x9004000C, ~0u }, { 0x81840028, ~0u }, { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x7D8803A6, ~0u },
    { 0x3860FFFE, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x480001C8, ~0u }, { 0x38000000, ~0u },
    { 0x900D0000, 0xFFFF0000 }, { 0x38000001, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90050000, ~0u }, { 0x38C30000, 0xFFFF0000 },
    { 0x38600000, ~0u }, { 0x80AD0000, 0xFFFF0000 }, { 0x80850014, ~0u }, { 0x80A50010, ~0u }, { 0x48000001, kBl },
    { 0x48000198, ~0u }, { 0x381F0040, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0x9004000C, ~0u },
    { 0x81840028, ~0u }, { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x7D8803A6, ~0u }, { 0x38600000, ~0u },
    { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x48000168, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x387F0040, ~0u },
    { 0x38000000, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x9004000C, ~0u }, { 0x81840028, ~0u }, { 0x280C0000, ~0u },
    { 0x41820010, ~0u }, { 0x7D8803A6, ~0u }, { 0x38600000, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl },
    { 0x48000134, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2800000E, ~0u }, { 0x4082002C, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x3800FFFF, ~0u }, { 0x3C600123, ~0u }, { 0x9004000C, ~0u }, { 0x38634567, ~0u }, { 0x48000001, kBl },
    { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x48000100, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x28000001, ~0u }, { 0x41820028, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000004, ~0u }, { 0x4182001C, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x28000005, ~0u }, { 0x41820010, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2800000E, ~0u },
    { 0x408200C4, ~0u }, { 0x83CD0000, 0xFFFF0000 }, { 0x807E0020, ~0u }, { 0x801E0014, ~0u }, { 0x7C030040, ~0u },
    { 0x408200B0, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x41820064, ~0u }, { 0x38800000, ~0u },
    { 0x908D0000, 0xFFFF0000 }, { 0x387F0040, ~0u }, { 0x3800000A, ~0u }, { 0x908D0000, 0xFFFF0000 }, { 0x906D0000, 0xFFFF0000 },
    { 0x901E000C, ~0u }, { 0x819E0028, ~0u }, { 0x280C0000, ~0u }, { 0x41820014, ~0u }, { 0x7D8803A6, ~0u },
    { 0x389E0000, ~0u }, { 0x3860FFFD, ~0u }, { 0x4E800021, ~0u }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u },
    { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u }, { 0x38600000, ~0u }, { 0x4E800021, ~0u },
    { 0x48000001, kBl }, { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u },
    { 0x40820044, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x387F0040, ~0u }, { 0x38000000, ~0u }, { 0x906D0000, 0xFFFF0000 },
    { 0x9004000C, ~0u }, { 0x81840028, ~0u }, { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x80640020, ~0u },
    { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x48000010, ~0u }, { 0x3C600000, 0xFFFF0000 },
    { 0x38630000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x8001001C, ~0u }, { 0x83E10014, ~0u }, { 0x83C10010, ~0u },
    { 0x38210018, ~0u }, { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };

// The 2001-2002 SDKs' (Melee, Star Fox Adventures: 373 words; the read commands are 1, 4, 5 and
// 14 only, the dummy block at +128; words 370-371, the epilogue's mtlr and addi, in either order) and the 2004-2005 SDK's (Thousand-Year Door, Pokemon XD: 406
// words, with a 17th command, 16, of its own, left to the game's code)
const uint32_t kCbBusyEarly[][2] = {
    { 0x7C0802A6, ~0u }, { 0x28030010, ~0u }, { 0x90010004, ~0u }, { 0x3C800000, 0xFFFF0000 }, { 0x9421FFE8, ~0u },
    { 0x93E10014, ~0u }, { 0x3BE40000, 0xFFFF0000 }, { 0x93C10010, ~0u }, { 0x4082002C, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x3800FFFF, ~0u }, { 0x3C600123, ~0u }, { 0x9004000C, ~0u }, { 0x38634568, ~0u }, { 0x48000001, kBl },
    { 0x48000001, kBl }, { 0x38600000, ~0u }, { 0x48000001, kBl }, { 0x48000574, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x28000003, ~0u }, { 0x41820010, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2800000F, ~0u }, { 0x408200EC, ~0u },
    { 0x546007BD, ~0u }, { 0x4182002C, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x3800FFFF, ~0u }, { 0x3C600123, ~0u },
    { 0x9004000C, ~0u }, { 0x38634567, ~0u }, { 0x48000001, kBl }, { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 },
    { 0x48000001, kBl }, { 0x4800052C, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x800D0000, 0xFFFF0000 },
    { 0x2800000F, ~0u }, { 0x4082000C, ~0u }, { 0x38000001, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x800D0000, 0xFFFF0000 },
    { 0x28000000, ~0u }, { 0x4182006C, ~0u }, { 0x38000007, ~0u }, { 0x83CD0000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 },
    { 0x387F0080, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x3800000A, ~0u }, { 0x906D0000, 0xFFFF0000 },
    { 0x901E000C, ~0u }, { 0x819E0028, ~0u }, { 0x280C0000, ~0u }, { 0x41820014, ~0u }, { 0x7D8803A6, ~0u },
    { 0x389E0000, ~0u }, { 0x3860FFFD, ~0u }, { 0x4E800021, ~0u }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u },
    { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u }, { 0x38600000, ~0u }, { 0x4E800021, ~0u },
    { 0x48000001, kBl }, { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u },
    { 0x40820490, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x38000007, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x9004000C, ~0u },
    { 0x38630000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x48000474, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000001, ~0u },
    { 0x41820028, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000004, ~0u }, { 0x4182001C, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x28000005, ~0u }, { 0x41820010, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2800000E, ~0u }, { 0x40820028, ~0u },
    { 0x80CD0000, 0xFFFF0000 }, { 0x3C80CC00, ~0u }, { 0x38846000, ~0u }, { 0x80840018, ~0u }, { 0x8006001C, ~0u },
    { 0x80A60020, ~0u }, { 0x7C040050, ~0u }, { 0x7C050214, ~0u }, { 0x90060020, ~0u }, { 0x54600739, ~0u },
    { 0x41820060, ~0u }, { 0x83CD0000, 0xFFFF0000 }, { 0x387F0080, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x3800000A, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x901E000C, ~0u }, { 0x819E0028, ~0u }, { 0x280C0000, ~0u },
    { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u }, { 0x3860FFFD, ~0u }, { 0x4E800021, ~0u },
    { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u }, { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u },
    { 0x38600000, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x480003BC, ~0u }, { 0x546007FF, ~0u },
    { 0x41820284, ~0u }, { 0x38800000, ~0u }, { 0x908D0000, 0xFFFF0000 }, { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u },
    { 0x41820060, ~0u }, { 0x908D0000, 0xFFFF0000 }, { 0x387F0080, ~0u }, { 0x83CD0000, 0xFFFF0000 }, { 0x3800000A, ~0u },
    { 0x908D0000, 0xFFFF0000 }, { 0x906D0000, 0xFFFF0000 }, { 0x901E000C, ~0u }, { 0x819E0028, ~0u }, { 0x280C0000, ~0u },
    { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u }, { 0x3860FFFD, ~0u }, { 0x4E800021, ~0u },
    { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u }, { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u },
    { 0x38600000, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x38800001, ~0u }, { 0x2C040000, ~0u },
    { 0x4082033C, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000001, ~0u }, { 0x41820028, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x28000004, ~0u }, { 0x4182001C, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000005, ~0u }, { 0x41820010, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x2800000E, ~0u }, { 0x40820054, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x80830020, ~0u },
    { 0x80030014, ~0u }, { 0x7C040040, ~0u }, { 0x4182000C, ~0u }, { 0x48000001, kBl }, { 0x480002F0, ~0u },
    { 0x381F0080, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0x38830000, ~0u }, { 0x9003000C, ~0u },
    { 0x81830028, ~0u }, { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x80640020, ~0u }, { 0x7D8803A6, ~0u },
    { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x480002BC, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000009, ~0u },
    { 0x41820028, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2800000A, ~0u }, { 0x4182001C, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x2800000B, ~0u }, { 0x41820010, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2800000C, ~0u }, { 0x40820068, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x2800000B, ~0u }, { 0x41820010, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2800000A, ~0u },
    { 0x40820014, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036020, ~0u }, { 0x5403103A, ~0u }, { 0x48000010, ~0u },
    { 0x3C60CC00, ~0u }, { 0x38636000, ~0u }, { 0x80630020, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x38BF0080, ~0u },
    { 0x38000000, ~0u }, { 0x90AD0000, 0xFFFF0000 }, { 0x9004000C, ~0u }, { 0x81840028, ~0u }, { 0x280C0000, ~0u },
    { 0x4182000C, ~0u }, { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x48000228, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x28000006, ~0u }, { 0x408200B8, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x38A4001C, ~0u },
    { 0x8004001C, ~0u }, { 0x28000000, ~0u }, { 0x40820074, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036020, ~0u },
    { 0x540007FF, ~0u }, { 0x41820034, ~0u }, { 0x381F0080, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x38000009, ~0u },
    { 0x9004000C, ~0u }, { 0x81840028, ~0u }, { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x7D8803A6, ~0u },
    { 0x3860FFFE, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x480001C8, ~0u }, { 0x38000000, ~0u },
    { 0x900D0000, 0xFFFF0000 }, { 0x38000001, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90050000, ~0u }, { 0x38C30000, 0xFFFF0000 },
    { 0x38600000, ~0u }, { 0x80AD0000, 0xFFFF0000 }, { 0x80850014, ~0u }, { 0x80A50010, ~0u }, { 0x48000001, kBl },
    { 0x48000198, ~0u }, { 0x381F0080, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x38000000, ~0u }, { 0x9004000C, ~0u },
    { 0x81840028, ~0u }, { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x7D8803A6, ~0u }, { 0x38600000, ~0u },
    { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x48000168, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x387F0080, ~0u },
    { 0x38000000, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x9004000C, ~0u }, { 0x81840028, ~0u }, { 0x280C0000, ~0u },
    { 0x41820010, ~0u }, { 0x7D8803A6, ~0u }, { 0x38600000, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl },
    { 0x48000134, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2800000E, ~0u }, { 0x4082002C, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x3800FFFF, ~0u }, { 0x3C600123, ~0u }, { 0x9004000C, ~0u }, { 0x38634567, ~0u }, { 0x48000001, kBl },
    { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x48000100, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x28000001, ~0u }, { 0x41820028, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000004, ~0u }, { 0x4182001C, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x28000005, ~0u }, { 0x41820010, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2800000E, ~0u },
    { 0x408200C4, ~0u }, { 0x83CD0000, 0xFFFF0000 }, { 0x807E0020, ~0u }, { 0x801E0014, ~0u }, { 0x7C030040, ~0u },
    { 0x408200B0, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x41820064, ~0u }, { 0x38800000, ~0u },
    { 0x908D0000, 0xFFFF0000 }, { 0x387F0080, ~0u }, { 0x3800000A, ~0u }, { 0x908D0000, 0xFFFF0000 }, { 0x906D0000, 0xFFFF0000 },
    { 0x901E000C, ~0u }, { 0x819E0028, ~0u }, { 0x280C0000, ~0u }, { 0x41820014, ~0u }, { 0x7D8803A6, ~0u },
    { 0x389E0000, ~0u }, { 0x3860FFFD, ~0u }, { 0x4E800021, ~0u }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u },
    { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u }, { 0x38600000, ~0u }, { 0x4E800021, ~0u },
    { 0x48000001, kBl }, { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u },
    { 0x40820044, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x387F0080, ~0u }, { 0x38000000, ~0u }, { 0x906D0000, 0xFFFF0000 },
    { 0x9004000C, ~0u }, { 0x81840028, ~0u }, { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x80640020, ~0u },
    { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x48000010, ~0u }, { 0x3C600000, 0xFFFF0000 },
    { 0x38630000, 0xFFFF0000 }, { 0x48000001, kBl }, { 0x8001001C, ~0u }, { 0x83E10014, ~0u }, { 0x83C10010, ~0u },
    { 0x00000000, 0x00000000 }, { 0x00000000, 0x00000000 }, { 0x4E800020, ~0u } };
const uint32_t kCbBusy17[][2] = {
    { 0x7C0802A6, ~0u }, { 0x28030010, ~0u }, { 0x90010004, ~0u }, { 0x3C800000, 0xFFFF0000 }, { 0x9421FFE8, ~0u },
    { 0x93E10014, ~0u }, { 0x3BE40000, 0xFFFF0000 }, { 0x93C10010, ~0u }, { 0x40820020, ~0u }, { 0x3C600123, ~0u },
    { 0x38634568, ~0u }, { 0x48000001, kBl }, { 0x48000001, kBl }, { 0x38600000, ~0u }, { 0x48000001, kBl },
    { 0x48000604, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000003, ~0u }, { 0x41820010, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x2800000F, ~0u }, { 0x408200E0, ~0u }, { 0x546007BD, ~0u }, { 0x41820020, ~0u }, { 0x3C600123, ~0u },
    { 0x38634567, ~0u }, { 0x48000001, kBl }, { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 }, { 0x48000001, kBl },
    { 0x480005C8, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x800D0000, 0xFFFF0000 }, { 0x2800000F, ~0u },
    { 0x4082000C, ~0u }, { 0x38000001, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u },
    { 0x4182006C, ~0u }, { 0x38000007, ~0u }, { 0x83CD0000, 0xFFFF0000 }, { 0x900D0000, 0xFFFF0000 }, { 0x387F0040, ~0u },
    { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x3800000A, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x901E000C, ~0u },
    { 0x819E0028, ~0u }, { 0x280C0000, ~0u }, { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u },
    { 0x3860FFFD, ~0u }, { 0x4E800021, ~0u }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u }, { 0x41820014, ~0u },
    { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u }, { 0x38600000, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl },
    { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u }, { 0x4082052C, ~0u },
    { 0x808D0000, 0xFFFF0000 }, { 0x38000007, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x9004000C, ~0u }, { 0x38630000, 0xFFFF0000 },
    { 0x48000001, kBl }, { 0x48000510, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x28040001, ~0u }, { 0x41820018, ~0u },
    { 0x3804FFFC, ~0u }, { 0x28000001, ~0u }, { 0x4081000C, ~0u }, { 0x2804000E, ~0u }, { 0x4082000C, ~0u },
    { 0x38000001, ~0u }, { 0x4800001C, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x7C040040, ~0u }, { 0x4082000C, ~0u },
    { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u }, { 0x41820028, ~0u },
    { 0x80CD0000, 0xFFFF0000 }, { 0x3C80CC00, ~0u }, { 0x38846000, ~0u }, { 0x80840018, ~0u }, { 0x8006001C, ~0u },
    { 0x80A60020, ~0u }, { 0x7C040050, ~0u }, { 0x7C050214, ~0u }, { 0x90060020, ~0u }, { 0x54600739, ~0u },
    { 0x41820060, ~0u }, { 0x83CD0000, 0xFFFF0000 }, { 0x387F0040, ~0u }, { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x3800000A, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x901E000C, ~0u }, { 0x819E0028, ~0u }, { 0x280C0000, ~0u },
    { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u }, { 0x3860FFFD, ~0u }, { 0x4E800021, ~0u },
    { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u }, { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u },
    { 0x38600000, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x48000440, ~0u }, { 0x546007FF, ~0u },
    { 0x41820314, ~0u }, { 0x38A00000, ~0u }, { 0x90AD0000, 0xFFFF0000 }, { 0x800D0000, 0xFFFF0000 }, { 0x28000010, ~0u },
    { 0x4082003C, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x381F0040, ~0u }, { 0x38600001, ~0u }, { 0x906D0000, 0xFFFF0000 },
    { 0x900D0000, 0xFFFF0000 }, { 0x90A4000C, ~0u }, { 0x81840028, ~0u }, { 0x280C0000, ~0u }, { 0x41820010, ~0u },
    { 0x7D8803A6, ~0u }, { 0x38600000, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x480003EC, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x28000000, ~0u }, { 0x41820060, ~0u }, { 0x90AD0000, 0xFFFF0000 }, { 0x387F0040, ~0u },
    { 0x83CD0000, 0xFFFF0000 }, { 0x3800000A, ~0u }, { 0x90AD0000, 0xFFFF0000 }, { 0x906D0000, 0xFFFF0000 }, { 0x901E000C, ~0u },
    { 0x819E0028, ~0u }, { 0x280C0000, ~0u }, { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u },
    { 0x3860FFFD, ~0u }, { 0x4E800021, ~0u }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u }, { 0x41820014, ~0u },
    { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u }, { 0x38600000, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl },
    { 0x38A00001, ~0u }, { 0x2C050000, ~0u }, { 0x4082037C, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x28030001, ~0u },
    { 0x41820018, ~0u }, { 0x3803FFFC, ~0u }, { 0x28000001, ~0u }, { 0x4081000C, ~0u }, { 0x2803000E, ~0u },
    { 0x4082000C, ~0u }, { 0x38000001, ~0u }, { 0x4800001C, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x7C030040, ~0u },
    { 0x4082000C, ~0u }, { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u },
    { 0x41820054, ~0u }, { 0x806D0000, 0xFFFF0000 }, { 0x80830020, ~0u }, { 0x80030014, ~0u }, { 0x7C040040, ~0u },
    { 0x4182000C, ~0u }, { 0x48000001, kBl }, { 0x48000318, ~0u }, { 0x381F0040, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x38000000, ~0u }, { 0x38830000, ~0u }, { 0x9003000C, ~0u }, { 0x81830028, ~0u }, { 0x280C0000, ~0u },
    { 0x41820010, ~0u }, { 0x80640020, ~0u }, { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl },
    { 0x480002E4, ~0u }, { 0x808D0000, 0xFFFF0000 }, { 0x3804FFF7, ~0u }, { 0x28000003, ~0u }, { 0x4181000C, ~0u },
    { 0x38000001, ~0u }, { 0x48000048, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x84030000, 0xFFFF0000 }, { 0x7C040040, ~0u },
    { 0x4082000C, ~0u }, { 0x38000001, ~0u }, { 0x48000030, ~0u }, { 0x84030000, 0xFFFF0000 }, { 0x7C040040, ~0u },
    { 0x4082000C, ~0u }, { 0x38000001, ~0u }, { 0x4800001C, ~0u }, { 0x80030000, 0xFFFF0000 }, { 0x7C040040, ~0u },
    { 0x4082000C, ~0u }, { 0x38000001, ~0u }, { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u },
    { 0x41820068, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2800000B, ~0u }, { 0x41820010, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x2800000A, ~0u }, { 0x40820014, ~0u }, { 0x3C60CC00, ~0u }, { 0x80036020, ~0u }, { 0x5403103A, ~0u },
    { 0x48000010, ~0u }, { 0x3C60CC00, ~0u }, { 0x38636000, ~0u }, { 0x80630020, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x38BF0040, ~0u }, { 0x38000000, ~0u }, { 0x90AD0000, 0xFFFF0000 }, { 0x9004000C, ~0u }, { 0x81840028, ~0u },
    { 0x280C0000, ~0u }, { 0x4182000C, ~0u }, { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl },
    { 0x4800021C, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000006, ~0u }, { 0x408200B8, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x38A4001C, ~0u }, { 0x8004001C, ~0u }, { 0x28000000, ~0u }, { 0x40820074, ~0u }, { 0x3C60CC00, ~0u },
    { 0x80036020, ~0u }, { 0x540007FF, ~0u }, { 0x41820034, ~0u }, { 0x381F0040, ~0u }, { 0x900D0000, 0xFFFF0000 },
    { 0x38000009, ~0u }, { 0x9004000C, ~0u }, { 0x81840028, ~0u }, { 0x280C0000, ~0u }, { 0x41820010, ~0u },
    { 0x7D8803A6, ~0u }, { 0x3860FFFE, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x480001BC, ~0u },
    { 0x38000000, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x38000001, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x90050000, ~0u },
    { 0x38C30000, 0xFFFF0000 }, { 0x38600000, ~0u }, { 0x80AD0000, 0xFFFF0000 }, { 0x80850014, ~0u }, { 0x80A50010, ~0u },
    { 0x48000001, kBl }, { 0x4800018C, ~0u }, { 0x381F0040, ~0u }, { 0x900D0000, 0xFFFF0000 }, { 0x38000000, ~0u },
    { 0x9004000C, ~0u }, { 0x81840028, ~0u }, { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x7D8803A6, ~0u },
    { 0x38600000, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x4800015C, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x387F0040, ~0u }, { 0x38000000, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x9004000C, ~0u }, { 0x81840028, ~0u },
    { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x7D8803A6, ~0u }, { 0x38600000, ~0u }, { 0x4E800021, ~0u },
    { 0x48000001, kBl }, { 0x48000128, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2800000E, ~0u }, { 0x40820020, ~0u },
    { 0x3C600123, ~0u }, { 0x38634567, ~0u }, { 0x48000001, kBl }, { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 },
    { 0x48000001, kBl }, { 0x48000100, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000001, ~0u }, { 0x41820028, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x28000004, ~0u }, { 0x4182001C, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x28000005, ~0u },
    { 0x41820010, ~0u }, { 0x800D0000, 0xFFFF0000 }, { 0x2800000E, ~0u }, { 0x408200C4, ~0u }, { 0x83CD0000, 0xFFFF0000 },
    { 0x807E0020, ~0u }, { 0x801E0014, ~0u }, { 0x7C030040, ~0u }, { 0x408200B0, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x28000000, ~0u }, { 0x41820064, ~0u }, { 0x38800000, ~0u }, { 0x908D0000, 0xFFFF0000 }, { 0x387F0040, ~0u },
    { 0x3800000A, ~0u }, { 0x908D0000, 0xFFFF0000 }, { 0x906D0000, 0xFFFF0000 }, { 0x901E000C, ~0u }, { 0x819E0028, ~0u },
    { 0x280C0000, ~0u }, { 0x41820014, ~0u }, { 0x7D8803A6, ~0u }, { 0x389E0000, ~0u }, { 0x3860FFFD, ~0u },
    { 0x4E800021, ~0u }, { 0x818D0000, 0xFFFF0000 }, { 0x280C0000, ~0u }, { 0x41820014, ~0u }, { 0x7D8803A6, ~0u },
    { 0x389E0000, ~0u }, { 0x38600000, ~0u }, { 0x4E800021, ~0u }, { 0x48000001, kBl }, { 0x38000001, ~0u },
    { 0x48000008, ~0u }, { 0x38000000, ~0u }, { 0x2C000000, ~0u }, { 0x40820044, ~0u }, { 0x808D0000, 0xFFFF0000 },
    { 0x387F0040, ~0u }, { 0x38000000, ~0u }, { 0x906D0000, 0xFFFF0000 }, { 0x9004000C, ~0u }, { 0x81840028, ~0u },
    { 0x280C0000, ~0u }, { 0x41820010, ~0u }, { 0x80640020, ~0u }, { 0x7D8803A6, ~0u }, { 0x4E800021, ~0u },
    { 0x48000001, kBl }, { 0x48000010, ~0u }, { 0x3C600000, 0xFFFF0000 }, { 0x38630000, 0xFFFF0000 }, { 0x48000001, kBl },
    { 0x8001001C, ~0u }, { 0x83E10014, ~0u }, { 0x83C10010, ~0u }, { 0x38210018, ~0u }, { 0x7C0803A6, ~0u },
    { 0x4E800020, ~0u } };

// A build, its variables and calls by word index (small data: executing, CurrCommand, the extra
// read command (0: none), NumInternalRetry, Canceling; the bl's of stateBusy and stateReady; the
// library's block's lis/addi and the addi that makes the dummy block from it)
struct CbBusyBuild
{
    const uint32_t (*table)[2];
    uint32_t n;
    uint16_t hi, lo, executing, curCmd, immCmd, retry, canceling, stateBusy, stateReady, dummyAt;
};
const CbBusyBuild kCbBusyBuilds[] = {
    { kCbBusy, (uint32_t)std::size(kCbBusy), 3, 6, 9, 19, 93, 138, 139, 190, 203, 192 },
    { kCbBusyEarly, (uint32_t)std::size(kCbBusyEarly), 3, 6, 9, 19, 0, 132, 133, 178, 191, 180 },
    { kCbBusy17, (uint32_t)std::size(kCbBusy17), 3, 6, 95, 16, 87, 132, 150, 201, 214, 203 },
};

struct
{
    int state = -1;
    uint32_t executing = 0, curCmd = 0, retry = 0, canceling = 0, immCmd = 0, dummy = 0, stateBusy = 0,
             stateReady = 0;
} s_cbBusy;
} // namespace

// static void cbForStateBusy(u32 intType)
PPC_OVERRIDE(cbForStateBusy)
{
    auto& v = s_cbBusy;
    if (v.state < 0)
    {
        v.state = 0;
        const uint32_t f = GameAddr(GA::cbForStateBusy);
        for (const CbBusyBuild& b : kCbBusyBuilds)
            if (f && !NoNative() && Matches(f, b.table, b.n))
            {
                // (DummyCommandBlock: the library's block + the addi's offset, 64 or 128)
                v.dummy = LisAddi(f, b.hi, b.lo) + (uint32_t)(int16_t)(Read32(f + 4 * b.dummyAt) & 0xFFFF);
                v.executing = Sda(ctx, f, b.executing);
                v.curCmd = Sda(ctx, f, b.curCmd);
                v.immCmd = b.immCmd ? Sda(ctx, f, b.immCmd) : 0;
                v.retry = Sda(ctx, f, b.retry);
                v.canceling = Sda(ctx, f, b.canceling);
                v.stateBusy = BlTarget(f + 4 * b.stateBusy);
                v.stateReady = BlTarget(f + 4 * b.stateReady);
                v.state = 1;
                break;
            }
        LOG_INFO("native DVD: cbForStateBusy's common cases {}", v.state ? "natively" : "stay the game's");
    }
    const uint32_t intType = (uint32_t)ctx.r[3];
    const uint32_t cmd = v.state ? Read32(v.curCmd) : 0;
    // (3 and 15, a disc change, and 16, Thousand-Year Door's own command, have paths of their
    // own before these: always the game's)
    const bool other = cmd == 3 || cmd >= 15;
    const bool read = !other && (cmd == 1 || cmd == 4 || cmd == 5 || cmd == 14 || (v.immCmd && cmd == Read32(v.immCmd)));
    const bool audio = !other && !read && cmd >= 9 && cmd <= 12;
    if (!v.state || intType != 1 || Read32(v.canceling) || !(read || audio))
    {
        PPC_ORIGINAL(cbForStateBusy);
        return;
    }
    const uint32_t block = Read32(v.executing);
    const uint32_t doneAt = BlockField(ctx, base, block, 32, true), sizeAt = BlockField(ctx, base, block, 28, false),
                   lengthAt = BlockField(ctx, base, block, 20, false), stateAt = BlockField(ctx, base, block, 12, true),
                   cbAt = BlockField(ctx, base, block, 40, false);
    if (!doneAt || !sizeAt || !lengthAt || !stateAt || !cbAt)
    {
        PPC_ORIGINAL(cbForStateBusy);
        return;
    }
    uint32_t result;
    if (read)
    {
        Write32(doneAt, Read32(doneAt) + Read32(sizeAt) - DI_Read32(0x18));   // (what the piece moved)
        result = Read32(doneAt);
    }
    else
    {
        const uint32_t imm = DI_Read32(0x20);
        result = (cmd == 10 || cmd == 11) ? imm << 2 : imm;   // (the play / start address, in words)
    }
    Write32(v.retry, 0);   // (NumInternalRetry)
    const uint32_t sp = (uint32_t)ctx.r[1];
    Write32(sp - 24, sp);
    ctx.r[1] = sp - 24;   // (the library's frame for the calls)
    if (read && result != Read32(lengthAt))
        CallGame(ctx, base, v.stateBusy, block);   // the next piece
    else
    {
        Write32(v.executing, v.dummy);
        Write32(stateAt, 0);   // (DVD_STATE_END)
        const uint32_t cb = Read32(cbAt);
        if (cb) CallGame(ctx, base, cb, result, block);
        CallGame(ctx, base, v.stateReady);
    }
    ctx.r[1] = sp;
}

// ---- DVDCheckDisk(void) (dvd.c): whether a disc is in, from the library's state and, when it is idle
// or the cover was opened (states 0 and 8 by its jump table), the DI's cover register (0x04: the
// cover's interrupt or open bit set means no disc). Batman Begins asks every frame (some 51 cover
// register reads a second). The 2003-2005 build (15 games), checked word for word (small-data
// offsets, bl targets and the lis/addi pairs masked). The state as the SDK works it out (fatal
// error -1, pausing 8, no command or the dummy one 0, else the command's), then its own jump
// table says which answer: "TRUE", "FALSE" or the cover check (the targets at words 36, 38 and
// 40). A state outside the table runs the game's code.
namespace {
const uint32_t kCheckDisk[][2] = {
    { 0x7C0802A6, ~0u }, { 0x90010004, ~0u }, { 0x9421FFF0, ~0u }, { 0x93E1000C, ~0u }, { 0x48000001, kBl },
    { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x4182000C, ~0u }, { 0x3880FFFF, ~0u }, { 0x48000048, ~0u },
    { 0x800D0000, 0xFFFF0000 }, { 0x2C000000, ~0u }, { 0x4182000C, ~0u }, { 0x38800008, ~0u }, { 0x48000034, ~0u },
    { 0x80AD0000, 0xFFFF0000 }, { 0x28050000, ~0u }, { 0x4082000C, ~0u }, { 0x38800000, ~0u }, { 0x48000020, ~0u },
    { 0x3C800000, 0xFFFF0000 }, { 0x38040000, 0xFFFF0000 }, { 0x7C050040, ~0u }, { 0x4082000C, ~0u }, { 0x38800000, ~0u },
    { 0x48000008, ~0u }, { 0x8085000C, ~0u }, { 0x38040001, ~0u }, { 0x2800000C, ~0u }, { 0x41810068, ~0u },
    { 0x3C800000, 0xFFFF0000 }, { 0x38840000, 0xFFFF0000 }, { 0x5400103A, ~0u }, { 0x7C04002E, ~0u }, { 0x7C0903A6, ~0u },
    { 0x4E800420, ~0u }, { 0x3BE00001, ~0u }, { 0x48000048, ~0u }, { 0x3BE00000, ~0u }, { 0x48000040, ~0u },
    { 0x3C80CC00, ~0u }, { 0x38846000, ~0u }, { 0x80840004, ~0u }, { 0x5480F7FF, ~0u }, { 0x4082000C, ~0u },
    { 0x548007FF, ~0u }, { 0x4182000C, ~0u }, { 0x3BE00000, ~0u }, { 0x4800001C, ~0u }, { 0x800D0000, 0xFFFF0000 },
    { 0x28000000, ~0u }, { 0x4182000C, ~0u }, { 0x3BE00000, ~0u }, { 0x48000008, ~0u }, { 0x3BE00001, ~0u },
    { 0x48000001, kBl }, { 0x7FE3FB78, ~0u }, { 0x80010014, ~0u }, { 0x83E1000C, ~0u }, { 0x38210010, ~0u },
    { 0x7C0803A6, ~0u }, { 0x4E800020, ~0u } };
struct
{
    int state = -1;   // -1: not checked; 0: not this build; 1: it is
    uint32_t fatal = 0, pausing = 0, executing = 0, dummy = 0, table = 0, waiting = 0, f = 0;
} s_checkDisk;
}

// BOOL DVDCheckDisk(void)
PPC_OVERRIDE(DVDCheckDisk)
{
    auto& v = s_checkDisk;
    if (v.state < 0)
    {
        const uint32_t f = GameAddr(GA::DVDCheckDisk);
        v.state = f && !NoNative() && Matches(f, kCheckDisk, std::size(kCheckDisk));
        if (v.state)
        {
            v.f = f;
            v.fatal = Sda(ctx, f, 5);       // FatalErrorFlag
            v.pausing = Sda(ctx, f, 10);    // PausingFlag
            v.executing = Sda(ctx, f, 15);  // executing
            v.dummy = LisAddi(f, 20, 21);   // DummyCommandBlock
            v.table = LisAddi(f, 30, 31);   // the switch's jump table
            v.waiting = Sda(ctx, f, 49);    // (a cover check's other condition: a flag of the library's)
        }
        LOG_INFO("native DVD: DVDCheckDisk {}", v.state ? "natively" : "stays the game's");
    }
    if (!v.state)
    {
        PPC_ORIGINAL(DVDCheckDisk);
        return;
    }
    int32_t state;
    if (Read32(v.fatal)) state = -1;
    else if (Read32(v.pausing)) state = 8;
    else
    {
        const uint32_t cmd = Read32(v.executing);
        state = (cmd == 0 || cmd == v.dummy) ? 0 : (int32_t)Read32(cmd + 12);
    }
    const uint32_t idx = (uint32_t)(state + 1);
    const uint32_t target = idx <= 12 ? Read32(v.table + 4 * idx) : 0;
    if (target == v.f + 4 * 36)
        ctx.r[3] = 1;
    else if (target == v.f + 4 * 38)
        ctx.r[3] = 0;
    else if (target == v.f + 4 * 40)
    {
        const uint32_t cover = DI_Read32(0x04);
        ctx.r[3] = ((cover >> 2) & 1) || (cover & 1) ? 0 : Read32(v.waiting) ? 0 : 1;
    }
    else
        PPC_ORIGINAL(DVDCheckDisk);   // (a state the table doesn't send to one of those: the game's code)
}

// Another program in main.dol's place (game_addrs.h): its DVD library's functions are checked again there, not
// called at the old program's addresses
ON_PROGRAM_SWITCH(NativeDvdProgramSwitched)
{
    s_read = decltype(s_read){};
    s_irq = decltype(s_irq){};
    s_busy = decltype(s_busy){};
    s_audio = decltype(s_audio){};
    s_cbBusy = decltype(s_cbBusy){};
    s_checkDisk = decltype(s_checkDisk){};
}
