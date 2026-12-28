// SPDX-License-Identifier: GPL-3.0-or-later
// dc_console.h: the Dreamcast's row for the hub (runtime/install/library_consoles.h): what its programs look like, and
// which library plays them. Its place in the list is one line in cmake/library_consoles.cmake.
#pragma once
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>

#include "dreamcast/dc_disc.h"
#include "dreamcast/dc_settings.h"
#include "install/library_consoles.h"

// Programs by themselves (homebrew as an ELF file; discs: dc_disc.h): for the SH processor, lower byte first (the Saturn's
// are the other way round), starting where the console puts a disc's program. dc_file.cpp looks at the rest.
// KallistiOS also makes plain .bin files: they have no header to know them by, so the hub can't take them.
inline bool DreamcastStart(const uint8_t* first, size_t size)
{
    return size >= 52 && std::memcmp(first, "\x7F" "ELF\x01\x01", 6) == 0 && first[16] == 2 && first[17] == 0 && first[18] == 42 && first[19] == 0 &&
           first[24] == 0 && first[25] == 0 && first[26] == 1 && (first[27] & 0x1F) == 0x0C;
}
inline bool IsDreamcast(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();                      // (the file holds no title)
    return DreamcastStart(rom, size);
}

inline const LibraryConsole kLibraryConsole_dc = {
    .rom = { .console = "dc", .name = "Dreamcast", .core = "core_dc", .family = "dc", .idPrefix = "DC", .extensions = ".elf",
             .pads = 4, .color = { 0.90f, 0.50f, 0.20f }, .recognise = IsDreamcast, .unfinished = false, .starts = DreamcastStart,
             .library = "recomparch_dreamcast",
             // (dc_family.cpp ReadPads())
             .buttons = "the D-pad and left stick are the console's own. A, B, X, Y and Start are the buttons of the same names, "
                        "and the triggers or shoulder buttons are the triggers.",
             .disc = DreamcastDisc },
    .files = "GDI, CDI, CHD, CUE, ISO, ELF",
    .noSystemFiles = "None needed: RecompArch has its own start-up program, system calls and font.",
    .settings = kDcSettings, .settingCount = std::size(kDcSettings),
    .otherFiles = ".bin .nrg .mds .ccd",
    .otherFilesSay = "RecompArch doesn't know this file. If it is Dreamcast homebrew, take the program's .elf file, or its disc as a "
                     ".gdi, .cdi, .chd, .cue or .iso file",
};
