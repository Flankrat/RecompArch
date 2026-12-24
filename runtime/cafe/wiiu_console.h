// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Wii U in the hub (install/library_consoles.h): its row. Hidden until it is shown on purpose (unfinished).
#include "cafe/cafe_program_file.h"
#include "cafe/cafe_settings.h"
#include "install/library_consoles.h"

inline bool IsWiiuProgram(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();       // (the file says nothing of its name)
    return cafe::IsRpx(rom, size);
}
inline const LibraryConsole kLibraryConsole_wiiu = {
    .rom = { .console = "wiiu", .name = "Wii U", .core = "core_wiiu", .family = "wiiu", .idPrefix = "WIIU", .extensions = ".rpx",
             .pads = 1, .color = { 0.25f, 0.65f, 0.85f }, .recognise = IsWiiuProgram, .unfinished = true, .starts = cafe::IsRpl,
             .library = "recomparch_wiiu" },
    .files = "RPX",
    .noSystemFiles = "None needed: RecompArch has its own replacements for the console's programs. Programs have to be decrypted already.",
    .settings = kRaCafeSettings, .settingCount = RA_CAFE_SETTING_COUNT,
};
