// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Nintendo 3DS's row for the hub (install/library_consoles.h): only standard headers and family.h
#include <cstring>
#include <string>

#include "install/library_consoles.h"
#include "n3ds/n3ds_settings.h"

// Homebrew (3DSX), a program (NCCH: .cxi, .app) or a card image (NCSD: .3ds, .cci)
inline bool N3dsStart(const uint8_t* first, size_t size)
{
    if (size >= 0x20 && !std::memcmp(first, "3DSX", 4)) return true;
    return size >= 0x104 && (!std::memcmp(first + 0x100, "NCCH", 4) || !std::memcmp(first + 0x100, "NCSD", 4));
}
inline bool IsN3ds(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();
    if (!N3dsStart(rom, size)) return false;
    // homebrew says where its icon file is: 16 languages of 0x200 bytes behind 8, each with a short name of 64 letters
    if (std::memcmp(rom, "3DSX", 4) || size < 0x2C || rom[4] < 0x2C) return true;
    const auto u32 = [&](size_t at) { return (uint32_t)rom[at] | (uint32_t)rom[at + 1] << 8 | (uint32_t)rom[at + 2] << 16 | (uint32_t)rom[at + 3] << 24; };
    const uint64_t icon = u32(0x20), english = icon + 8 + 0x200;
    if (!icon || english + 0x80 > size || std::memcmp(rom + icon, "SMDH", 4)) return true;
    for (int i = 0; i < 64; i++)
    {
        const uint32_t c = (uint32_t)rom[english + 2 * i] | (uint32_t)rom[english + 2 * i + 1] << 8;
        if (!c) break;
        if (c < 0x20 || c > 0x7E) { title.clear(); break; }      // (then the hub names it after its file)
        title += (char)c;
    }
    return true;
}
inline const LibraryConsole kLibraryConsole_n3ds = {
    .rom = { .console = "n3ds", .name = "Nintendo 3DS", .core = "core_n3ds", .family = "n3ds", .idPrefix = "N3DS", .extensions = ".3dsx .cxi",
             .pads = 1, .color = { 0.80f, 0.20f, 0.25f }, .recognise = IsN3ds, .unfinished = true, .starts = N3dsStart,
             .library = "recomparch_n3ds" },
    .files = "3DSX or CXI (not encrypted)",
    .noSystemFiles = "None needed: RecompArch has its own replacements for the console's system and font.",
    .settings = kRaN3dsSettings, .settingCount = RA_N3DS_SETTING_COUNT,
};
