// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The made-up console's row (runtime/install/library_consoles.h): what a console's own header looks like.
#include "install/library_consoles.h"
#include "madeup_settings.h"

#include <cstring>

inline bool MadeupStart(const uint8_t* first, size_t size) { return size >= 12 && std::memcmp(first, "MADE-UP", 8) == 0; }
inline bool IsMadeup(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();
    return MadeupStart(rom, size);
}

inline const char* MadeupInstead(const uint8_t* rom, size_t size)
{
    return size >= 8 && std::memcmp(rom, "MADELOCK", 8) == 0 ? "a locked made-up game, which can't be played" : nullptr;
}

inline const LibraryConsole kLibraryConsole_madeup = {
    .rom = { .console = "madeup", .name = "Made-up Console", .core = "core_madeup", .family = "madeup", .idPrefix = "MADE", .extensions = ".madeup .bin",
             .pads = 2, .color = { 0.90f, 0.30f, 0.70f }, .recognise = IsMadeup, .unfinished = true, .starts = MadeupStart, .instead = MadeupInstead,
             .library = "recomparch_madeup" },
    .files = "MADEUP, BIN",
    .noSystemFiles = "None needed: there is no such console.",
    .settings = kMadeupSettings,
    .settingCount = MADEUP_SETTING_COUNT,
    .insteadAnywhere = true,
    .otherFiles = ".madedisc .img",
    .otherFilesSay = "RecompArch doesn't know this file. If it is a made-up game, take its .madeup file",
};
