// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The consoles the hub knows: one row each, so what a player sees of a console (its name, its
// colour in the game list, the key file it may ask for, whether GameTDB has covers for it) is
// written down once. A new console family adds its row in consoles.cpp and shows up everywhere
// a screen goes through this table.
//
// A row is only used when this program has that console (AppInfo::kHas*, from CMake): players
// never see a console their version can't play. An unfinished console's row is left out too, as
// the hub leaves it out (install/rom_games.h RomConsole_At), unless RECOMP_UNFINISHED_CONSOLES=1.
#include "install/player_key.h"

#include <cstddef>
#include <string>

struct ConsoleInfo
{
    const char* id;          // the recipes' console folder and GameInfo::console: "gc", "x360"
    const char* name;        // as players know it: "GameCube"
    const char* family;      // its config.ini section and family.h id ("x360"); "": this program's own
    float color[3];          // of its name in the game list
    bool needsKey;           // whether some of its games are encrypted with a console-wide key ...
    PlayerKey key;           // ... and which (only when needsKey)
    const char* covers;      // its folder on art.gametdb.com ("wii"; "": no covers there)
    const char* files;       // the game files it installs from, for the player
    // for a console that needs no BIOS or firmware file of the player's: why not, shown in green on its page (nullptr: nothing
    // said). One with needsKey too wants the key file for its encrypted games only: its page has both lines
    const char* noSystemFiles = nullptr;
};

// The choice of a console beside the games is only shown from this many consoles with games on (with
// fewer, sorting by console does); the hub's and the Android app's rule
inline constexpr size_t kConsoleListFrom = 5;

// This program's consoles, sorted by name
size_t Consoles_Count();
const ConsoleInfo& Consoles_At(size_t i);
// The console with this id or this name (nullptr: none, or one this program doesn't have)
const ConsoleInfo* Console_Find(const std::string& id);
const ConsoleInfo* Console_ByName(const std::string& name);
// The name for an id: an id without a row is shown as it is ("" for none)
std::string Console_Name(const char* id);
