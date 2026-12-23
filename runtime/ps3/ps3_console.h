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
inline const LibraryConsole kLibraryConsole_ps3 = {
    .rom = { .console = "ps3", .name = "PlayStation 3", .core = "core_ps3", .family = "ps3", .idPrefix = "PS3", .extensions = ".elf",
             .pads = 4, .color = { 0.25f, 0.27f, 0.32f }, .recognise = IsPs3, .unfinished = true, .starts = Ps3Start,
             .library = "recomparch_ps3" },
    .files = "ELF",
    .noSystemFiles = "None needed: RecompArch has its own version of the console's system.",
    .settings = kPs3Settings, .settingCount = uint32_t(std::size(kPs3Settings)),
};
