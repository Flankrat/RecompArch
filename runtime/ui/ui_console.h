// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the launcher, settings and Mods tab show depends on the chosen game's console: Wii
// Remotes, the HOME button and the speaker only for Wii games, GameCube controllers for
// GameCube games (and Wii games that read one), Gecko codes and mods for both, the Xbox
// programs' own settings for theirs. A build without any game of a console (AppInfo::kHas*,
// from CMake) leaves that console's parts out altogether: the checks below are then false
// at compile time and the compiler drops what they guard.
#include "app_info.h"
#include "../game.h"
#include "../install/rom_games.h"

// The hub's Options > Configuration (the global settings) is being drawn: no game is the
// chosen one for what is shown, so every console the build has shows its settings
inline bool g_uiAllConsoles = false;

// the chosen game; in a one-game build that game even before it is installed
inline const GameInfo* UiGame()
{
    if (g_uiAllConsoles) return nullptr;
    const GameInfo* g = Game_Current();
    return g ? g : (kGameCount == 1 ? kGames[0] : nullptr);
}

// whether something of this console applies: the build has the console and the chosen game
// is from it (no game chosen yet: everything the build has is shown)
inline bool UiShows(bool buildHas, const char* console)
{
    if (!buildHas) return false;
    const GameInfo* g = UiGame();
    return !g || Game_Is(g, console);
}

inline bool UiWii() { return UiShows(AppInfo::kHasWii, "wii"); }
inline bool UiGameCube() { return UiShows(AppInfo::kHasGameCube, "gc"); }
// a GameCube or Wii game (this exe runs it: Gecko codes, mods)
inline bool UiGcWii() { return UiWii() || UiGameCube(); }
// a game of another core (Xbox 360, Xbox): its own program, settings partly from here
inline bool UiExternal() { return (AppInfo::kHasXbox360 || AppInfo::kHasXbox) && Game_IsExternal(UiGame()); }
inline bool UiXbox360() { return UiExternal() && Game_Is(UiGame(), "x360"); }
inline bool UiXbox() { return UiExternal() && Game_Is(UiGame(), "xbox"); }
// a small console's game (install/rom_games.h): its console, else null
inline const RomConsole* UiRom() { return AppInfo::kHasGameBoy || AppInfo::kHasGenesis ? RomConsole_Of(UiGame()) : nullptr; }
// a game of any other console family than GameCube/Wii's: the settings every console shares and
// its family's own, no mods
inline bool UiOtherFamily() { return UiExternal() || UiRom(); }
