// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "config.h"
// Where each game's own things live. The hub (a program with several games, RecompArch.exe)
// keeps everything of one game in a folder of its own:
//   games/<folder>/   game/<release ID>/  the installed disc(s)
//                     game_code/          the game's code library (runtime/cpu/game_dll.h)
//                     nand/               saves (and the Wii's system files)
//                     mods/ textures/ gecko/ mod_cache/
//                     config.ini          the game's own settings
// next to the shared program, build kit and shader cache. The hub's own config.ini holds
// the last game played and the settings a game starts from the first time it is picked.
// A one-game program (a developer's standalone build) keeps all of it next to its exe, as
// before. <folder> is GameInfo::folder (the recipe's app_name without "RecompArch_"; an older
// recipe's without "Recomp": a game keeps its folder through the Dec 2026 rename).
#include "game.h"

#include <filesystem>
#include <string>
#include <vector>

// Whether games have folders of their own (a program with more than one game)
bool GameFolder_PerGame();
// A game's folder: <user dir>/games/<folder>/ in the hub, else the user dir itself
std::filesystem::path GameFolder_Of(const GameInfo& game);
// The folder of the game picked now (Game_Current), else the user dir
std::filesystem::path GameFolder_Current();
// Every installed release: in each game's folder (games/*/game/<ID>/), and in the flat
// game/ folder of the user dir or the source checkout (a standalone build, a development
// build, installs from before the hub had game folders)
std::vector<std::filesystem::path> GameFolder_FindInstalls(const std::filesystem::path& flatGameDir);
// Where a new install of this release goes: <its game's folder>/game/<ID>/ in the hub,
// else flatGameDir/<ID>/. A disc without a recipe in the hub (an experimental game,
// install/local_games.h): games/<its title in CamelCase>/game/<ID>/ (title: the disc header's)
std::filesystem::path GameFolder_InstallDir(const std::string& gameId, const std::filesystem::path& flatGameDir,
                                            const std::string& title = "");
// The settings for every game of a console (Options > Settings; the hub only, else ""):
// consoles/<its id>.ini in the hub's folder. There only once something was set for that console.
std::filesystem::path GameFolder_ConsoleSettings(const char* console);
// Makes the game's settings the ones in use (the hub only): the hub's config.ini (the global
// settings), its console's file and the game's own config.ini on top, each holding only what differs
// (config.h Config_UseLayered). Called whenever a game is picked.
void GameFolder_UseSettings(const GameInfo& game);
// The console (its id, "gc") of the game whose settings were last taken into use that way; "": none yet
const char* GameFolder_SettingsConsole();
// A game's settings as it would play with them (the global settings, its console's and its own
// config.ini on top), without making them the ones in use: what its build needs to know (fully native,
// recompiled sound). The one-game program: the settings in use.
Config GameFolder_SettingsOf(const GameInfo& game);
// Remembers the game folder last played in the hub's own config.ini (the hub only; a
// one-game program keeps it in its config.ini, Config::dataDir)
void GameFolder_RememberLast(const std::string& dataDir);
