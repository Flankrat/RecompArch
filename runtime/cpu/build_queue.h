// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// "Build all": the code of every installed game that needs it, built one after another
// (cpu/game_build.h runs one build at a time), as the player's version of the toolbox's
// allgames_batch. A game needs it when its code library isn't there, was made from older
// scripts than this program's (its code stamp, tools/code_stamp.py, differs), or isn't built
// with the code mods that are on in its settings. One game failing doesn't stop the rest; the
// queue can be paused (after the game being built) or cancelled (that build stops too).
// The hub (ui/launcher.cpp) and the Android app (app_jni.cpp) drive it from the place that
// polls the build, since a build's "finished" is reported once.
#include "../game.h"
#include "game_build.h"   // (GameBuildMode)

#include <filesystem>
#include <string>
#include <vector>

struct BuildQueueItem
{
    const GameInfo* game = nullptr;       // (null until a game from a disc image is installed)
    std::string releaseId;
    std::string title;                    // what the window shows (the game's, or the disc's)
    std::filesystem::path data;           // its installed files
    std::string reason;                   // why it needs building ("Not built yet", ...)
    // a game in the player's game folders that isn't installed yet: installed from this disc
    // image into installTo first, then built (BuildQueue_NotInstalled)
    std::filesystem::path image, installTo;
    enum class State { Waiting, Installing, Building, Built, Failed, Cancelled } state = State::Waiting;
    std::string message;                  // how its build went
    std::string note;                     // what installing it left to say (InstallProgress::note), or ""
    // BuildQueue_Find: a library to look for this program's stamp in (BuildQueue_CheckStamps)
    std::filesystem::path stampFile;
    std::string stamp;
    // how it is built (game_build.h): a game whose library is there but was made by an older
    // version is first checked for whether its code changed at all (IfChanged), so one this
    // program's scripts don't change isn't built again; Check only finds out
    GameBuildMode mode = GameBuildMode::Build;
    bool unchanged = false;               // its check found the code the same (nothing built)
    int changedFiles = -1;                // a Check: how many of its code files changed
    bool installedOnly = false;           // Built, but there was nothing to build: it plays without (rom_build.h RomBuild_Wanted)
};

// The installed games (these install folders) whose code may need building, with why. Reads
// each game's own settings (the code mods that are on; the current game's are back after), so
// it runs on the thread that owns the settings; quick (it only looks whether files are there).
// A game whose library is there gets its stamp checked by BuildQueue_CheckStamps.
std::vector<BuildQueueItem> BuildQueue_Find(const std::vector<std::filesystem::path>& installs);
// Reads each library's stamp from its file (no loading): a game built from this program's
// scripts is dropped, the others are "Built by an older version". Blocking (a few seconds for
// big libraries; files only): a worker thread.
void BuildQueue_CheckStamps(std::vector<BuildQueueItem>& items);
// A game in a game folder that isn't installed: an item that installs it from its disc image
// (into installTo, as the hub's own install would) and then builds it
BuildQueueItem BuildQueue_NotInstalled(const std::filesystem::path& image, const std::string& releaseId,
                                       const std::string& title, const std::filesystem::path& installTo);

// Starts building these, in order (the first one at once). false when a build already runs.
bool BuildQueue_Start(std::vector<BuildQueueItem> items, std::string& error);
// Forgets a queue that has ended (its items and counts), so a new list can be shown
void BuildQueue_Clear();

struct BuildQueueState
{
    bool active = false;                  // started and not over yet
    bool paused = false;                  // no next build will start (the current one finishes)
    std::vector<BuildQueueItem> items;
    int current = -1;                     // the item being built (or installed)
    int built = 0, failed = 0, installed = 0;
    int unchanged = 0;                    // checked and found the same (counted in built too)
    uint64_t installDone = 0, installTotal = 0;   // the install under way: bytes written of
    bool finished = false;                // it just ended (once, to the one polling)
};

// Steps it: takes the running build's "finished" (GameBuild_Poll) and starts the next game.
// Call it instead of GameBuild_Poll while the queue is active; build gets the build's state.
BuildQueueState BuildQueue_Poll(struct GameBuildState* build = nullptr);
// The state without stepping it (for windows that only show it)
BuildQueueState BuildQueue_Peek();
bool BuildQueue_Active();
void BuildQueue_Pause(bool paused);
// Stops the build under way and the ones after it
void BuildQueue_Cancel();
