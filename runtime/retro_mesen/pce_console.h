// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The TurboGrafx-16's row in the hub (runtime/install/library_consoles.h). Its family is a library beside the program:
// pce_family.cpp, cmake/pce.cmake.
#include "install/library_consoles.h"
#include "install/rom_disc.h"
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
    if (size >= sizeof kSync && !std::memcmp(rom, kSync, sizeof kSync)) return "a track of a CD (choose its .cue file)";
    if (size >= 4 && !std::memcmp(rom, "HESM", 4)) return "music without its game";
    return nullptr;
}

// A CD game: the second sector of its first data track says so, which is what the System Card looks for as well (the "IPL", as
// homebrew's kits write it). Its code runs in the console's memory, so there is no program to compile ahead: the build step gets
// a mark and that sector (tools/pce/recompile.py CD_MARK) and makes a library without code.
inline bool PceDiscRow(DiscSource& disc, RomDisc& out)
{
    if (disc.medium() == DiscMedium::GdRom) return false;
    for (const DiscTrack& t : disc.tracks())
    {
        if (t.kind == DiscTrackKind::Audio) continue;
        uint8_t boot[2048];
        if (!disc.read_data(t.start + 1, 1, boot) || std::memcmp(boot + 0x20, "PC Engine CD-ROM SYSTEM", 23)) return false;
        static const char kMark[] = "RecompArch: a PC Engine CD";
        out.program.assign(kMark, kMark + sizeof kMark);
        out.program.insert(out.program.end(), boot, boot + sizeof boot);
        out.numberInName = true;
        return true;
    }
    return false;
}

inline const LibraryConsole kLibraryConsole_pce = {
    .rom = { .console = "pce", .name = "TurboGrafx-16", .core = "core_pce", .family = "pce", .idPrefix = "PCE", .extensions = ".pce",
             .pads = 4, .color = { 0.95f, 0.55f, 0.15f }, .recognise = IsPce, .unfinished = false, .starts = nullptr, .instead = PceInstead,
             .library = "recomparch_pce",
             // (pce_family.cpp Buttons())
             .buttons = "the D-pad or left stick moves. B is I and A is II. For games made for six buttons, X is III, Y is IV, and "
                        "the left and right shoulder buttons are V and VI. Start is Run, and Back is Select.",
             .disc = PceDiscRow },
    .files = "PCE, CUE, CHD, ISO",
    // (cards start by themselves; the row of the System Card file, which CD games need, is on its page: ui/launcher.cpp)
    .noSystemFiles = "Cards need none. CD games need your System Card file.",
    .settings = kRaPceSettings,
    .settingCount = RA_PCE_SETTING_COUNT,
};
