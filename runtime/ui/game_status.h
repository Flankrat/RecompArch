// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The two things a game list says about every game, in the same words wherever there is a list (the
// hub's, ui/game_list.cpp; the Android app's, platform/android/app_jni.cpp): its status, what can be
// done with it now, and its compatibility, how well it runs (README.md, Games). Plain data, no window.
#include <filesystem>
#include <string>

struct GameInfo;
struct TestedGame;

struct GameStatus
{
    std::string status;         // "Ready", "Not built yet", "Rebuild needed", "Not installed", "Update available", "Not supported", ...
    std::string compat;         // "Playable", "Functional", "In progress", "Experimental"; "": can't be told
    bool ready = false;         // its code is built: Play should work
    bool experimental = false;  // a disc without a recipe (local_games.h) that we haven't tested
    bool unplayable = false;    // an Xbox disc no recipe knows, which can't be installed or tried
    const TestedGame* tested = nullptr;   // a disc without a recipe that we have tried: what we saw
};

// An installed game. game: null for an install this program doesn't know. built: its code library is
// there; outdated: another core's library made by an older build kit (external.h External_Outdated);
// damaged: the library is there but not whole (GameStatus_LibraryDamaged), so it counts as not built
GameStatus GameStatus_Installed(const GameInfo* game, const std::string& id, bool built, bool outdated, bool damaged = false);
// Whether a game's library file is there but not whole (platform/library_check.h). For lists, on the window's thread: a file is
// only opened again when its size or time has changed
bool GameStatus_LibraryDamaged(const std::filesystem::path& library);
// A game file that isn't installed. game: null when no recipe knows it
GameStatus GameStatus_NotInstalled(const GameInfo* game, const std::string& id);
// The console (consoles.h: its id) of a game, or for one no recipe knows what its ID says ("": can't be told)
std::string GameStatus_Console(const GameInfo* game, const std::string& id);
// Whether a compatibility is one to be glad of (the lists draw it green, the others amber)
bool GameStatus_RunsWell(const std::string& compat);
// A disc without a recipe that we have played (TestedStatus::Plays): Functional rather than Experimental
bool GameStatus_TestedFunctional(const std::string& id);
