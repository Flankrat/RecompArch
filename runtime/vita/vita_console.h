// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The PlayStation Vita's row for the hub (install/library_consoles.h): only standard headers and family.h
#include <string>

#include "install/library_consoles.h"
#include "vita/vita_package.h"

// (every zip begins so; whether there is a Vita program inside, IsVita says)
inline bool VitaStart(const uint8_t* first, size_t size) { return size >= 4 && first[0] == 'P' && first[1] == 'K' && first[2] == 3 && first[3] == 4; }
inline bool IsVita(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();
    return vita::LookAtPackage({rom, size}, &title) == vita::PackageKind::Fine;
}
inline const char* VitaInstead(const uint8_t* rom, size_t size)
{
    return vita::LookAtPackage({rom, size}) == vita::PackageKind::Encrypted ? "an encrypted PlayStation Vita game, which this version can't read; homebrew that is not encrypted can be played" : nullptr;
}
inline const LibraryConsole kLibraryConsole_vita = {
    .rom = { .console = "vita", .name = "PlayStation Vita", .core = "core_vita", .family = "vita", .idPrefix = "VITA", .extensions = ".vpk",
             .pads = 1, .color = { 0.20f, 0.45f, 0.85f }, .recognise = IsVita, .unfinished = true, .starts = VitaStart, .instead = VitaInstead,
             .library = "recomparch_vita" },
    .files = "VPK, or eboot.bin in the game's folder",
    .noSystemFiles = "None needed: RecompArch has its own replacement for the console's system.",
    .needsKey = true, .key = PlayerKey::Vita,
};
