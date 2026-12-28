// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The compiled code of the small consoles' games (install/rom_games.h): built by
// tools/build_rom_code.py into the same place as any game's (game_dll.h GameDll_Path), but loaded by
// the console family that plays it (retro/retro_family.cpp), never by GameDll_Load.
#include "../game.h"

#include <filesystem>
#include <string>
#include <vector>

enum class RomBuildState
{
    UpToDate,
    NotBuilt,     // the game can still be played, interpreted, but the hub asks for the build first
    Damaged,      // it is there, but not whole (platform/library_check.h): the hub asks for a build, as for NotBuilt
    Outdated,     // another version of this program built it
    MoreCode,     // the game ran code that isn't in it yet (retro_family.h kRetroMissedFile)
};
RomBuildState RomBuild_State(const GameInfo& game);
// Whether this game plays with compiled code, so that it has to be built: yes, unless its console's games play interpreted
// and the player hasn't chosen otherwise (install/rom_games.h compiledSetting; the global, its console's or its own settings).
// If not, RomBuild_State is UpToDate: there is nothing to do, whether an old build is there or not. True for every other game
bool RomBuild_Wanted(const GameInfo& game);
// The same in a few words, for the build list; "" when up to date
std::string RomBuild_Reason(const GameInfo& game);

// The arguments for tools/build_rom_code.py, after the script's own path (install: the game's
// folder with rom.bin)
std::vector<std::string> RomBuild_Args(const GameInfo& game, const std::filesystem::path& install,
                                       const std::filesystem::path& out, const std::filesystem::path& work);
