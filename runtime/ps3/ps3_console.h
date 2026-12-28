// SPDX-License-Identifier: GPL-3.0-or-later
// The PlayStation 3's row for the hub (install/library_consoles.h): which files are its games, its name, its settings.
// Its library: ps3_family.cpp, cmake/ps3.cmake. Its build step: tools/library_cores/core_ps3.py.
#pragma once

#include "install/library_consoles.h"
#include "ps3/ps3_settings.h"

#include <cstring>
#include <iterator>
#include <string>

// A readable program for the console's main processor: an ELF file, 64 bits, big end first, an executable for the 64-bit PowerPC.
// (The Wii U's and the GameCube's are for 32 bits, the other consoles' .elf for other processors.) Locked ones (.self) start with "SCE".
inline bool Ps3Start(const uint8_t* first, size_t size)
{
    return size >= 64 && !std::memcmp(first, "\x7F" "ELF\x02\x02", 6) && first[16] == 0 && first[17] == 2 && first[18] == 0 && first[19] == 21;
}
inline bool IsPs3(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear(); // (the file has no name of its own: the hub takes the file's)
    return Ps3Start(rom, size);
}
// What a player may try instead, for the hub's sentence ("this is ..."). By the first bytes: a program file for discs and the store begins
// with "SCE" and the version 2 (the Vita's have 3), and says at 8 with which key it is locked (from 0x8000 on: with none, as
// homebrew tools make them); a package with 7F "PKG" and the kind 1 (2: PSP and Vita); a disc's second sector with "PlayStation3".
inline const char* Ps3Instead(const uint8_t* first, size_t size)
{
    const auto is = [&](size_t at, const char* text, size_t length) { return size >= at + length && !std::memcmp(first + at, text, length); };
    if (is(0, "SCE\0\0\0\0\2", 8) && size >= 10)
        return first[8] & 0x80 ? "a PlayStation 3 program in a wrapping (.self); it can be installed when it is called .self, or EBOOT.BIN as in its game's folder"
                               : "a locked PlayStation 3 program, as commercial games have it; a game is installed from its EBOOT.BIN, homebrew from its .elf file";
    if (is(0, "\x7FPKG", 4) && is(6, "\0\1", 2)) return "a PlayStation 3 package (.pkg), which can't be installed yet; homebrew that ends in .elf can";
    if (is(0x800, "PlayStation3", 12)) return "a PlayStation 3 disc, which this version can't read";
    return nullptr;
}
inline const LibraryConsole kLibraryConsole_ps3 = {
    .rom = { .console = "ps3", .name = "PlayStation 3", .core = "core_ps3", .family = "ps3", .idPrefix = "PS3", .extensions = ".elf",
             .pads = 4, .color = { 0.25f, 0.27f, 0.32f }, .recognise = IsPs3, .unfinished = false, .starts = Ps3Start, .instead = Ps3Instead,
             .library = "recomparch_ps3",
             // (ps3_family.cpp ReadPad)
             .buttons = "the D-pad and both sticks are the console's own. A is Cross, B is Circle, X is Square and Y is Triangle. The shoulder buttons "
                        "are L1 and R1, the triggers L2 and R2, the pressed sticks L3 and R3, Start is Start, and Back is Select." },
    .files = "ELF, EBOOT.BIN in the game's folder, or a disc's ISO",
    .noSystemFiles = "None needed: RecompArch has its own version of the console's system.",
    .settings = kPs3Settings, .settingCount = uint32_t(std::size(kPs3Settings)),
    .needsKey = true, .key = PlayerKey::Ps3,
    .insteadAnywhere = true, // (a disc or a program is known by its first bytes, whatever the file is called)
};
