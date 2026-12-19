// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Games of other cores (Xbox 360: cores/x360, Xbox: cores/xbox). Each is its own program,
// built by that core's project, kept in cores/<console>/ next to this exe. The launcher
// installs these games like any other and Play starts their program in place of this one,
// with the installed data and the launcher's settings on its command line.
//
// Why a separate program: that is how the cores were first built, when RecompArch was
// GPL-2.0-or-later and the Xbox 360 runtime's (ReXGlue SDK) Apache-2.0 code could not be
// combined with it. Under GPL-3.0-or-later it can, so the cores may move into this exe.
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
