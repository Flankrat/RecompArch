// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What the launcher, settings and Mods tab show depends on the chosen game's console: Wii
// Remotes, the HOME button and the speaker only for Wii games, GameCube controllers for
// GameCube games (and Wii games that read one), Gecko codes and mods for both, the Xbox
// programs' own settings for theirs. A build without any game of a console (AppInfo::kHas*,
// from CMake) leaves that console's parts out altogether: the checks below are then false
// at compile time and the compiler drops what they guard.
#include "app_info.h"
#include "../consoles.h"
#include "../game.h"
#include "install/library_consoles.h"
#include "../install/rom_games.h"

#include <cstring>

// The hub's Options > Settings (the global settings) is being drawn: only what every console
// shares is shown; no game is the chosen one
inline bool g_uiAllConsoles = false;
// A console's page in Options > Settings is being drawn (its id, "gc"): that console's settings, as
// for a game of it but with no game chosen; nullptr: not
inline const char* g_uiConsole = nullptr;
// A game's settings are being drawn: its console, which counts while the game itself isn't known (its code
// isn't built yet); nullptr: not
inline const char* g_uiGameConsole = nullptr;

// the chosen game; in a one-game build that game even before it is installed
inline const GameInfo* UiGame()
{
    if (g_uiAllConsoles || g_uiConsole) return nullptr;
    const GameInfo* g = Game_Current();
    return g ? g : (kGameCount == 1 ? kGames[0] : nullptr);
}

// whether something of this console applies: the build has the console and the chosen game
// is from it (no game chosen yet: everything the build has is shown)
inline bool UiShows(bool buildHas, const char* console)
{
    if (!buildHas) return false;
    if (g_uiConsole) return strcmp(g_uiConsole, console) == 0;
    const GameInfo* g = UiGame();
    if (!g && g_uiGameConsole && *g_uiGameConsole) return strcmp(g_uiGameConsole, console) == 0;
    return !g || Game_Is(g, console);
}

inline bool UiWii() { return UiShows(AppInfo::kHasWii, "wii"); }
inline bool UiGameCube() { return UiShows(AppInfo::kHasGameCube, "gc"); }
// a GameCube or Wii game (this exe runs it: Gecko codes, mods)
inline bool UiGcWii() { return UiWii() || UiGameCube(); }
// a small console's game (install/rom_games.h), or such a console's page: its console, else null
inline const RomConsole* UiRom()
{
    if (!AppInfo::kHasGameBoy && !AppInfo::kHasGba && !AppInfo::kHasNes && !AppInfo::kHasSnes && !AppInfo::kHasGenesis && !AppInfo::kHasVirtualBoy && !AppInfo::kHasNds && !LibraryConsole_At(0)) return nullptr;
    const char* console = g_uiConsole ? g_uiConsole : UiGame() ? nullptr : g_uiGameConsole;
    if (!console || !*console) return RomConsole_Of(UiGame());
    for (size_t i = 0; const RomConsole* c = RomConsole_At(i); i++)
        if (strcmp(c->console, console) == 0) return c;
    return nullptr;
}
// a game of another core (Xbox 360, Xbox): its own program, settings partly from here
inline bool UiExternal()
{
    if (!AppInfo::kHasXbox360 && !AppInfo::kHasXbox) return false;
    if (const char* console = g_uiConsole ? g_uiConsole : UiGame() ? nullptr : g_uiGameConsole; console && *console)
    {
        const ConsoleInfo* c = Console_Find(console);
        return c && *c->family && !UiRom();
    }
    return Game_IsExternal(UiGame());
}
inline bool UiXbox360() { return UiExternal() && UiShows(AppInfo::kHasXbox360, "x360"); }
inline bool UiXbox() { return UiExternal() && UiShows(AppInfo::kHasXbox, "xbox"); }
// a game of any other console family than GameCube/Wii's: the settings every console shares and
// its family's own, no mods
inline bool UiOtherFamily() { return UiExternal() || UiRom(); }
