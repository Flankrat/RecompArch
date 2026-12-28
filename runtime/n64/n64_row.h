// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Nintendo 64's row in the hub (runtime/install/library_consoles.h). Its family is a library beside the program:
// n64_family.cpp, cmake/n64.cmake.
#include "install/library_consoles.h"
#include "n64/n64_card.h"
#include "n64/n64_settings.h"

inline bool IsN64(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();
    const int order = n64_card_order(rom, size);
    if (order < 0) return false;
    char name[21];
    n64_card_title(rom, order, name);
    title = name;
    return true;
}
inline const char* N64Instead(const uint8_t* rom, size_t size)
{
    // (the magnetic disks of the 64DD, which only came out in Japan: the first sector begins like this in the copies there are)
    if (size == 64458560 && rom[0] == 0xE8 && rom[1] == 0x48 && rom[2] == 0xD3 && rom[3] == 0x16) return "a disk for the 64DD";
    return nullptr;
}

inline const LibraryConsole kLibraryConsole_n64 = {
    .rom = { .console = "n64", .name = "Nintendo 64", .core = "core_n64", .family = "n64", .idPrefix = "N64", .extensions = ".z64 .v64 .n64",
             .pads = 4, .color = { 0.25f, 0.62f, 0.32f }, .recognise = IsN64, .unfinished = false, .starts = nullptr, .instead = N64Instead,
             .library = "recomparch_n64",
             // (n64_family.cpp Buttons())
             .buttons = "the left stick is the stick, and the D-pad is the direction pad. A is A and X is B. The left trigger is Z, and "
                        "the shoulder buttons are L and R; the right trigger is R as well. The right stick is the four C buttons, and "
                        "Y and B are C-left and C-down too. Start is Start." },
    .files = "Z64, V64, N64",
    .noSystemFiles = "None needed.",
    .settings = kRaN64Settings,
    .settingCount = RA_N64_SETTING_COUNT,
};
