// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The PlayStation Vita's row for the hub (install/library_consoles.h): only standard headers and family.h
#include <string>

#include "install/library_consoles.h"
#include "vita/vita_package.h"

inline constexpr size_t kVitaInMemory = 64u << 20;
// (every zip begins so; whether there is a Vita program inside, IsVita says)
inline bool VitaStart(const uint8_t* first, size_t size) { return size >= 4 && first[0] == 'P' && first[1] == 'K' && first[2] == 3 && first[3] == 4; }
// (of a file over 64 MB only so much is in memory)
inline vita::PackageKind VitaKind(const uint8_t* rom, size_t size, std::string* title = nullptr)
{
    return vita::LookAtPackage({rom, size < kVitaInMemory ? size : kVitaInMemory}, title, size);
}
inline bool IsVita(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear();
    return VitaKind(rom, size, &title) == vita::PackageKind::Fine;
}
inline const char* VitaInstead(const uint8_t* rom, size_t size)
{
    return VitaKind(rom, size) == vita::PackageKind::Encrypted ? "an encrypted PlayStation Vita game, which this version can't read; homebrew that is not encrypted can be played" : nullptr;
}
inline const LibraryConsole kLibraryConsole_vita = {
    .rom = { .console = "vita", .name = "PlayStation Vita", .core = "core_vita", .family = "vita", .idPrefix = "VITA", .extensions = ".vpk",
             .pads = 1, .color = { 0.20f, 0.45f, 0.85f }, .recognise = IsVita, .unfinished = false, .starts = VitaStart, .instead = VitaInstead,
             .largest = 0xFFFFFFFF,     // (a zip can't be larger. An encrypted game: 64 MB, locked_games.cpp)
             .library = "recomparch_vita",
             // (vita_family.cpp ReadControls())
             .buttons = "the D-pad and both sticks are the console's own. A is Cross, B is Circle, X is Square and Y is Triangle. "
                        "The shoulder buttons are L and R, Start is Start, and Back is Select. The mouse is the finger on the "
                        "screen: hold its left button down to touch. The triggers touch the left and right half of the console's "
                        "back." },
    .files = "VPK, or eboot.bin in the game's folder",
    .noSystemFiles = "None needed: RecompArch has its own replacement for the console's system.",
    .needsKey = true, .key = PlayerKey::Vita,
};
