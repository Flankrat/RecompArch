// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Saturn's row in the hub (runtime/install/library_consoles.h).
#include "install/library_consoles.h"
#include "saturn/saturn_settings.h"

#include <cstring>

// ---- Saturn programs by themselves (homebrew as an ELF file, not yet a disc): for a SuperH processor, higher byte first (the
// Dreamcast's have the lower one first), a finished program. It holds no title. Plain code (.bin) has nothing to know it by.
inline bool SaturnStart(const uint8_t* first, size_t size)
{
    return size >= 52 && std::memcmp(first, "\x7F" "ELF\x01\x02", 6) == 0 && first[16] == 0 && first[17] == 2 && first[18] == 0 && first[19] == 42;
}
inline bool IsSaturn(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();
    return SaturnStart(rom, size);
}

inline const LibraryConsole kLibraryConsole_saturn = {
    // (unfinished: hidden until its games' discs can be installed, or shown for homebrew alone)
    .rom = { .console = "saturn", .name = "Sega Saturn", .core = "core_saturn", .family = "saturn", .idPrefix = "SAT", .extensions = ".elf",
             .pads = 2, .color = { 0.55f, 0.60f, 0.70f }, .recognise = IsSaturn, .unfinished = true, .starts = SaturnStart,
             .library = "recomparch_saturn",
             // (family.cpp Buttons())
             .buttons = "the D-pad or left stick moves. A and B are A and B, the right shoulder button is C, X and Y are X and Y, "
                        "and the left shoulder button is Z. The triggers are L and R, and Start is Start." },
    .files = "ELF",
    .noSystemFiles = "None needed: RecompArch has its own start-up program.",
    .settings = kRaSaturnSettings,
    .settingCount = RA_SATURN_SETTING_COUNT,
};
