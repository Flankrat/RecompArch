// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Games of other cores (Xbox 360: cores/x360, Xbox: cores/xbox). Each is its own program,
// built by that core's project, kept in cores/<console>/ next to this exe. The launcher
// installs these games like any other and Play starts their program in place of this one,
// with the installed data and the launcher's settings on its command line.
//
// Why a separate program and not part of this exe: the Xbox 360 runtime (ReXGlue SDK)
// contains code under the Apache-2.0 licence, which is not compatible with version 2 of the
// GPL. This program is GPL-2.0-or-later and stays usable under version 2, so the two are not
// combined into one executable. Starting one program from another is allowed. Apache-2.0
// code stays out of this program (see CONTRIBUTING.md).
#include <filesystem>
#include <string>
#include <vector>

struct GameInfo;
struct GameRelease;

// Where the game's program is (it may not be built: External_ProgramBuilt)
std::filesystem::path External_ProgramPath(const GameInfo& game);
bool External_ProgramBuilt(const GameInfo& game);
// The program's command line for installed data (title.game_root and the settings); bridged:
// it gets its controllers from this program's pad bridge (below)
std::vector<std::string> External_Args(const GameInfo& game, const std::filesystem::path& data, bool bridged);
// Starts the game's program. On Windows this process stays while it runs, as its pad bridge
// (cores/bridge/recomparch_pad_bridge.h): it reads the controllers with the Xbox controller
// mappings (Options > Controllers) and hands the game four finished Xbox controllers, and the
// hotkeys and (hubChild) the hub's Stop / Fullscreen reach the game; it ends with the program.
// Elsewhere (or RECOMP_NO_PAD_BRIDGE=1) the program takes this process's place and reads the
// controllers itself. Returns only on failure, with error set.
bool External_Run(const GameRelease& release, const std::filesystem::path& data, bool hubChild, std::string& error);
