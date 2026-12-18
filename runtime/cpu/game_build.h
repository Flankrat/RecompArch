// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// The launcher's "Build the game's code": runs tools/build_game_code.py
// with the Python shipped next to the program (the build kit, tools/stage_build_kit.py), which
// makes the game's code from the installed disc and compiles it into the library
// runtime/cpu/game_dll.cpp loads. Watched from the launcher's frame loop.
#include "../game.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// How a build goes: in full; or first finding out whether this program's scripts change the
// game's code at all (tools/build_game_code.py --check / --if-changed). When they don't, the
// library already there is noted as standing for them (game_dll.h GameDll_StandsFor) instead of
// being built again: an update that changed only how other games' code is made, or nothing that
// reaches the code, asks for no build. Check stops there either way; IfChanged then builds a
// game whose code changed (compiling only the files that did).
enum class GameBuildMode { Build, Check, IfChanged };

struct GameBuildState
{
    // what runs: building the game's code, setting up a mod release (GameBuild_SetUpMod), or
    // noting the layout of an unsupported version's code for a report (GameBuild_StartLayout)
    enum class Kind { Code, ModSetup, Layout } kind = Kind::Code;
    std::filesystem::path installed;  // ModSetup: the release's folder it made
    bool running = false;
    int step = 0, steps = 2;          // 1: reading the game's code, 2: compiling it
    uint32_t done = 0, total = 0;     // files compiled (0 0 while there is no count)
    std::string text;                 // what it is doing
    bool finished = false;            // it just ended (once; then ok and message say how)
    bool ok = false;
    std::string message;
    GameBuildMode mode = GameBuildMode::Build;
    // a Check or IfChanged that ended well: the code was the same (unchanged, nothing was
    // built), or how many of its files changed (Check: to compile; -1 when not known)
    bool unchanged = false;
    int changedFiles = -1;
};

// Whether this program can build the game's code here: its kit (Python and the scripts) is
// next to it, or, for a development build, the source folder it was built from with a Python
// on the PATH. why says what's missing.
bool GameBuild_Available(std::string& why);
// Starts building the game's code (the library GameDll_Path names), with these code mod
// folders in load order (the Mods tab's "Rebuild with code mods"; none for the plain game);
// mode: GameBuildMode (a check whether the code changed first, or only that)
bool GameBuild_Start(const GameInfo& game, std::string& error,
                     const std::vector<std::filesystem::path>& mods = {}, GameBuildMode mode = GameBuildMode::Build);
// Notes where the installed disc's code is, for a report about a version of the game that
// isn't supported yet (tools/build_game_code.py --layout-only, which runs tools/
// layout_report.py: addresses, sizes and checksums, no code) into <game>-layout.txt next to
// the build log, where crash reports take it from. Runs like a build (one at a time).
bool GameBuild_StartLayout(const GameInfo& game, std::string& error);
// A piece of the game's code compiled while it plays (tools/hot_entry.py, cpu/hot_code.cpp): the
// program and arguments that make it (the build kit's Python and scripts, the game's build
// folder) into piece for release releaseId entered at addr; false if there is no build kit.
// image: code the game loaded its own way, as it was in memory (from imageBase): the piece is
// compiled from those bytes (tools/hot_entry.py --image)
bool GameBuild_HotCommand(const GameInfo& game, const std::string& releaseId, uint32_t addr,
                          const std::string& module, const std::filesystem::path& piece,
                          std::filesystem::path& python, std::vector<std::string>& args,
                          std::filesystem::path& root, const std::filesystem::path& image = {}, uint32_t imageBase = 0);
// Where a game's pieces compiled while it plays are kept: its build folder's hot/ (the hub),
// else the program's own folder's
std::filesystem::path GameBuild_HotDir(const GameInfo& game);
struct ModRelease;
// Sets up a mod release like Project+ (tools/mod_release.py, with the same Python and the
// same progress and status as a build): its folder (GameFolder_InstallDir) gets the hard-linked
// disc files of the installed base release in baseDir plus the mod's files from zip. Only one
// build or setup runs at a time.
bool GameBuild_SetUpMod(const ModRelease& mod, const std::filesystem::path& baseDir,
                        const std::filesystem::path& flatGameDir, const std::filesystem::path& zip,
                        std::string& error);
// The build's state; the launcher calls it every frame while it runs (it alone: "finished"
// is reported once, to it).
GameBuildState GameBuild_Poll();
// The same state without taking "finished" (for the Mods tab's progress bar and message).
GameBuildState GameBuild_Peek();
// Stops it (and the compilers it started).
void GameBuild_Cancel();
// The build's log (its scripts' output)
std::filesystem::path GameBuild_Log(const GameInfo& game);
// What a build keeps so the next one takes seconds instead of minutes (the generated C++,
// the generator's work files and the compiled objects; about 1 GB for Brawl), in bytes. Only
// a published program's own (its build kit's) folders: 0 for a development build, whose are
// its source folder's.
uint64_t GameBuild_CacheSize(const GameInfo& game);
// An experimental game whose recipe (games/<game>/recipe/recipe.json) was made by an older SDK
// search than this program's (its "finder_version" below kSdkFinderVersion): building it again
// remakes the recipe (tools/build_game_code.py does when it sees the same), with what the newer
// search finds; the hub offers that as an update
bool GameBuild_RecipeOutdated(const GameInfo& game);
// Removes them (the library stays; the next build starts from scratch). Not while building.
bool GameBuild_ClearCache(const GameInfo& game, std::string& error);
