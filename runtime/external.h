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

// ---- an Xbox or Xbox 360 game inside this program (batches 6 and 7 of the Xbox cores plan, Dec 2026)
// Its console family, "xbox" (cores/xbox/host/family.c) or "x360" (cores/x360/host/
// x360_family.cpp), both behind family/family.h, is a library built per game next to its
// program: <program's folder>/<program's name>/recomparch_xbox.dll or recomparch_x360.dll (.so
// elsewhere). The hub child loads it and plays the game in its own process: no pad bridge and
// no separate program, the picture through the compositor, the sound through this program's
// output, the controllers from its mappings (main.cpp).
std::filesystem::path External_FamilyPath(const GameInfo& game);
// Whether the game should play that way: an original Xbox game with RECOMP_XBOX_FAMILY on, or
// an Xbox 360 game with RECOMP_X360_FAMILY on (both on unless set to 0; 0 plays the game as its
// own program through the pad bridge, the fallback kept until batch 8 retires it). The library
// must also be there (main.cpp falls back to the program when it isn't, or doesn't load).
bool External_FamilyWanted(const GameInfo& game);
// Test runs: the pad RECOMP_BRIDGE_SCRIPT (a timeline for port 1) or RECOMP_BRIDGE_TEST (a fixed
// port 1) gives for a port instead of the controllers; false when neither is set
struct XboxPadState;
bool External_TestPad(int port, XboxPadState& state);
