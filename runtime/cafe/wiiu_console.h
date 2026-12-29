// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Wii U in the hub (install/library_consoles.h): its row.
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
             .pads = 1, .color = { 0.25f, 0.65f, 0.85f }, .recognise = IsWiiuProgram, .unfinished = false, .starts = cafe::IsRpl, .instead = cafe::InsteadOfRpx,
             .library = "recomparch_wiiu",
             // (cafe_family.cpp ReadPad())
             .buttons = "the D-pad and both sticks are the GamePad's. The four buttons count by where they lie, as on the GamePad: "
                        "A is B, B is A, X is Y and Y is X. The shoulder buttons are L and R, the triggers ZL and ZR, Start is "
                        "Plus, and Back is Minus. While the GamePad's picture is the one shown, the mouse is the finger on its "
                        "screen: hold its left button down to touch.",
             .folder = cafe::FoldersUp, .program = cafe::MainProgram },
    .files = "RPX (a decrypted game's is in its code folder), WUD, WUX, or title.tmd in the game's folder",
    .noSystemFiles = "None needed: RecompArch has its own replacements for the console's programs.",
    .settings = kRaCafeSettings, .settingCount = RA_CAFE_SETTING_COUNT,
    .needsKey = true, .key = PlayerKey::WiiU,
    .otherFiles = ".rpl .wuhb .wua .wud .wux",
    .otherFilesSay = "this Wii U file can't be installed: take the game's decrypted .rpx file (in its code folder), or a whole disc image (.wud, .wux) if this version "
                     "reads encrypted games. Bundles (.wuhb), archives (.wua) and libraries (.rpl) can't be played yet",
};
