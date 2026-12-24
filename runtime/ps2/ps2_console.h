// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The PlayStation 2's row in the hub (runtime/install/library_consoles.h): its family is the library recomparch_ps2 (ps2_family.cpp).
#include "install/library_consoles.h"

#include <cstring>

// A PlayStation 2 program file: an ELF of 32 bits, little-endian, that can be run (type 2), for MIPS. The PSP's are the same but for the
// kind of processor in e_flags: the PlayStation 2's names its own (0x00920000, the R5900), the PSP's its own (0x00A20000).
inline bool Ps2Start(const uint8_t* first, size_t size)
{
    const auto word = [&](size_t at) { return first[at] | first[at + 1] << 8 | first[at + 2] << 16 | (uint32_t)first[at + 3] << 24; };
    return size >= 52 && std::memcmp(first, "\x7F" "ELF\1\1", 6) == 0 && word(16) == (2u | 8u << 16) && (word(36) & 0x00FF0000) == 0x00920000;
}
inline bool IsPs2(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear(); // (a program file doesn't name itself)
    return Ps2Start(rom, size);
}

inline const LibraryConsole kLibraryConsole_ps2 = {
    .rom = { .console = "ps2", .name = "PlayStation 2", .core = "core_ps2", .family = "ps2", .idPrefix = "PS2", .extensions = ".elf",
             .pads = 2, .color = { 0.20f, 0.30f, 0.80f }, .recognise = IsPs2, .unfinished = true, .starts = Ps2Start,
             .library = "recomparch_ps2",
             // (ps2_family.cpp)
             .buttons = "the D-pad and both sticks are the console's own. A is Cross, B is Circle, X is Square and Y is Triangle. "
                        "The shoulder buttons are L1 and R1, the triggers L2 and R2, the pressed sticks L3 and R3, Start is Start, "
                        "and Back is Select." },
    .files = "ELF",
    .noSystemFiles = "None needed: RecompArch has its own stand-in for the console's system software.",
};
