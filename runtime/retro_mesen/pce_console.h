// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The TurboGrafx-16's row in the hub (runtime/install/library_consoles.h). Its family is a library beside the program:
// pce_family.cpp, cmake/pce.cmake.
#include "install/library_consoles.h"
#include "retro_mesen/pce_card.h"
#include "retro_mesen/pce_settings.h"

#include <cstring>

inline bool IsPce(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();   // (a card has no name in it)
    return pce_card_kind(rom, size) != 0;
}
inline const char* PceInstead(const uint8_t* rom, size_t size)
{
    static const char kSync[12] = { 0, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0 };
    if (size >= sizeof kSync && !std::memcmp(rom, kSync, sizeof kSync)) return "a CD game (RecompArch plays the cards)";
    if (size >= 4 && !std::memcmp(rom, "HESM", 4)) return "music without its game";
    return nullptr;
}

inline const LibraryConsole kLibraryConsole_pce = {
    .rom = { .console = "pce", .name = "TurboGrafx-16", .core = "core_pce", .family = "pce", .idPrefix = "PCE", .extensions = ".pce",
             .pads = 4, .color = { 0.95f, 0.55f, 0.15f }, .recognise = IsPce, .unfinished = false, .starts = nullptr, .instead = PceInstead,
             .library = "recomparch_pce",
             // (pce_family.cpp Buttons())
             .buttons = "the D-pad or left stick moves. B is I and A is II. For games made for six buttons, X is III, Y is IV, and "
                        "the left and right shoulder buttons are V and VI. Start is Run, and Back is Select." },
    .files = "PCE",
    .noSystemFiles = "None needed: the cards start by themselves.",
    .settings = kRaPceSettings,
    .settingCount = RA_PCE_SETTING_COUNT,
};
