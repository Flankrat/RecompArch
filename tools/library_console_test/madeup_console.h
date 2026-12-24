// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The made-up console's row (runtime/install/library_consoles.h): what a console's own header looks like.
#include "install/library_consoles.h"
#include "install/rom_disc.h"
#include "madeup_settings.h"

#include <cstring>
#include <filesystem>
#include <system_error>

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

// A made-up disc: "MADE-UP DISC", the disc's number and how many there are in the first sector, the game in GAME.BIN
inline bool MadeupDisc(DiscSource& disc, RomDisc& out)
{
    uint8_t first[2048];
    if (!disc.read_data(0, 1, first) || std::memcmp(first, "MADE-UP DISC", 12) != 0) return false;
    out.title = DiscFiles_Text(first + 32, 32);
    if (first[12]) out.number = first[12], out.count = first[13], out.set = out.title;
    if (first[14]) { out.refuse = "this made-up disc is locked"; return true; }
    DiscFile game;
    if (DiscFiles_Find(disc, "DATA/GAME.BIN", game)) DiscFiles_Read(disc, game, out.program);
    return true;
}
// A made-up game with files beside it: MAIN.madeup in a folder that has a DATA folder too
inline int MadeupFolder(const std::filesystem::path& file)
{
    std::error_code ec;
    return file.filename() == "MAIN.madeup" && std::filesystem::is_directory(file.parent_path() / "DATA", ec) ? 1 : 0;
}

inline const LibraryConsole kLibraryConsole_madeup = {
    .rom = { .console = "madeup", .name = "Made-up Console", .core = "core_madeup", .family = "madeup", .idPrefix = "MADE", .extensions = ".madeup .bin",
             .pads = 2, .color = { 0.90f, 0.30f, 0.70f }, .recognise = IsMadeup, .unfinished = true, .starts = MadeupStart, .instead = MadeupInstead,
             .library = "recomparch_madeup", .disc = MadeupDisc, .folder = MadeupFolder },
    .files = "MADEUP, BIN",
    .noSystemFiles = "None needed: there is no such console.",
    .settings = kMadeupSettings,
    .settingCount = MADEUP_SETTING_COUNT,
    .insteadAnywhere = true,
    .otherFiles = ".madedisc .img",
    .otherFilesSay = "RecompArch doesn't know this file. If it is a made-up game, take its .madeup file",
};
