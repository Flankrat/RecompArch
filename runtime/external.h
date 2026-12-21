// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Games of other cores (Xbox 360: cores/x360, Xbox: cores/xbox). Each core's project builds,
// for each installed game, a console family library (family/family.h) next to this exe:
// cores/<console>/<program's name>/recomparch_x360.dll or recomparch_xbox.dll (.so elsewhere).
// The hub child loads it and plays the game in its own process, as every GameCube and Wii game
// plays: the picture through the compositor into the hub's window, the sound through this
// program's output, the controllers from its mappings, the settings from its pages (main.cpp,
// family/family_host.cpp; batches 6-8 of the Xbox cores plan, Dec 2026).
//
// The same build also makes the game's own program (cores/<console>/<program's name>.exe: the
// core's standalone entry, with ReXGlue's / xboxrecomp's own window, controllers and settings).
// Players never get it: this program used to start it and hand it its controllers through a
// "pad bridge", which batch 8 retired. It stays only as a hidden developer option for comparing
// a problem with the core's own behaviour: RECOMP_DEV_OWN_PROGRAM=1 (or the old switches
// RECOMP_X360_FAMILY=0 / RECOMP_XBOX_FAMILY=0) starts it in place of this process, reading its
// controllers itself in a window of its own.
#include <filesystem>
#include <string>
#include <vector>

struct GameInfo;
struct GameRelease;

// The game's console family library (it may not be built yet). A player's hub builds it from
// their own disc with the build kit next to this program (the launcher's "Build", tools/
// build_xbox_code.py; batch 10) into the game's folder like a GameCube/Wii game's code,
// games/<Name>/game_code/<game>.dll; a developer's build of this program makes the one above
// (External_DevLibraryPath). The player's one wins when both are there.
std::filesystem::path External_FamilyPath(const GameInfo& game);
// The developer's build's library, cores/<console>/<program's name>/recomparch_<console>.dll
std::filesystem::path External_DevLibraryPath(const GameInfo& game);
// The core's runtime folder next to this exe (cores/x360: ReXGlue's DLLs and SDL3; cores/xbox):
// where Windows finds the libraries the game's library needs, wherever that one is
std::filesystem::path External_CoreDir(const GameInfo& game);
// The game's picture for the game list (made with its library, or with its program)
std::filesystem::path External_IconPath(const GameInfo& game);
// Whether the player's own build of the library was made with another build kit than the one
// next to this program (cores/kit_stamp.txt vs <library>.stamp): an update changed the cores,
// so it is to be built again
bool External_Outdated(const GameInfo& game);
// Whether the player's library there was put there, not built by this program's kit (no
// <library>.stamp: the Android app's "Import game code" of a library built on a PC). It plays;
// Build all offers to build it here.
bool External_Imported(const GameInfo& game);
// Whether this program's build kit builds the game's library: everywhere the kit has its core.
// The Android app builds Xbox 360 games with the Xbox 360 build kit in its APK (batch 12 stage
// 3: cores/x360/sdk/native-libs.txt in the unpacked kit), never original Xbox games yet.
bool External_KitBuilds(const GameInfo& game);
// The game's own program (the developer option above)
std::filesystem::path External_ProgramPath(const GameInfo& game);
// Whether the game can be played: its library is built (with the developer option on: its
// program is)
bool External_Built(const GameInfo& game);
// The file External_Built looks for, for messages
std::filesystem::path External_BuiltPath(const GameInfo& game);
// Whether the developer option is on for this game (RECOMP_DEV_OWN_PROGRAM=1, or the game's
// console's old family switch set to 0)
bool External_DevProgram(const GameInfo& game);
// The developer option: the program's command line for installed data
std::vector<std::string> External_Args(const GameInfo& game, const std::filesystem::path& data);
// The developer option: the game's program takes this process's place, in a window of its own,
// reading the controllers itself (hubChild, Windows: this process stays as its parent until it
// ends, because the hub's job would end it with this process; the hub's Stop closes it). Returns
// only on failure, with error set.
bool External_RunProgram(const GameRelease& release, const std::filesystem::path& data, bool hubChild,
                         std::string& error);
