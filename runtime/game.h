// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The games this exe can play. Every recipe (recipes/<console>/<game>/recipe.json) is built in
// (CMake generates the table, game_registry.cpp); the installed disc's game ID picks the
// release and with it the game (Region_Select). Nothing is selected before that.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

struct GameInfo
{
    const char* id;              // recipe folder, e.g. "blackknight"
    const char* title;           // "Sonic and the Black Knight"
    const char* releaseNames;    // "USA, Europe or Japan"
    uint32_t gameBananaId;       // GameBanana game page of its mods (0: none)
    const char* motionProfile;   // how the gamepad drives Wii Remote motion: "sword" or "" (none)
    // region names a mod's mod.ini may give instead of a game ID: { name, game ID }
    const std::pair<const char*, const char*>* modRegions;
    size_t modRegionCount;
    // the game's names for the 12 Wii Remote button bindings (recipe.json "input_actions",
    // order of Config::bind), shown in the settings; null: the buttons' own names
    const char* const* inputActions;
    // the recipe's core: "core_gc_wii" (this exe runs it) or "core_x360" / "core_xbox"
    const char* core;
    // a game of another core is its own program, built by that core's project
    // (cores/x360, cores/xbox): its path next to this exe without the extension,
    // e.g. "cores/x360/RecompArch_FreeRiders". Empty for the games this exe runs itself.
    const char* program;
    // its console: the recipe's folder (recipes/<console>/<game>): "gc", "wii", "x360", "xbox"
    const char* console;
    // its own folder in the hub, games/<folder>/ (game_folder.h): the recipe's app_name
    // without "RecompArch_" (an older recipe's without "Recomp"), e.g. "Brawl"
    const char* folder;
    // a game without a recipe built into this exe: a disc the player installed whose recipe
    // is made on their PC when its code is built (local_games.h). The launcher marks it
    // experimental. (Left out of the generated table's initializers: false there.)
    bool experimental;
    // a Wii game most players play with a GameCube controller (recipe.json "controller":
    // "gamecube", Brawl): a controller set to Auto is one (input/pad_hle.cpp Gamepad_Type).
    // Otherwise Auto is a Wii Remote on a Wii game: every Wii game takes one, while some
    // that link the GameCube pad library never let it play (Metroid Prime 3).
    bool gameCubeController;
    // another core's game: settings its program needs for this game, one per line,
    // "<setting>=<value>" (recipe.json "program_settings"), passed as --<setting>=<value> on
    // every start (external.cpp External_Args). Like Dolphin's per-game settings, but from what
    // that core's emulator (Xenia, for the Xbox 360 core's ReXGlue) needs for the game.
    // Null: none.
    const char* programSettings = nullptr;
    // a Kinect game (recipe.json "body_actions"): what each Xbox controller control does in the
    // game's motion controls, "<control>=<action>" (control: the Xbox controller's names in
    // Options > Controllers, input/xbox_mapping.cpp), null-ended. The settings' Input tab lists
    // them, so a player knows which control to map to a key or another controller for each
    // body action (batch 9). Null: not a Kinect game.
    const char* const* bodyActions = nullptr;
};

// A game this exe doesn't run itself: the launcher installs it and starts its program
// (runtime/external.cpp)
inline bool Game_IsExternal(const GameInfo* g) { return g && g->program && *g->program; }

// Which console a game is from. The settings, launcher and Mods tab show only what applies
// to the chosen game; together with AppInfo::kHas* (app_info.h) what no game of the build
// uses is left out of the build.
inline bool Game_Is(const GameInfo* g, const char* console) { return g && g->console && !strcmp(g->console, console); }

extern const GameInfo* const kGames[];   // every game built into this exe
extern const size_t kGameCount;
// Every game this exe can play: the built-in ones (kGames), then the experimental ones
// found installed in the hub (local_games.h). Use these instead of kGames to list games.
size_t Game_Count();
const GameInfo* Game_At(size_t i);

// The game being played, or null before a release is selected (launcher, installer).
const GameInfo* Game_Current();
void Game_SetCurrent(const GameInfo* game);
// "Sonic and the Black Knight (USA, Europe or Japan)", one per game, joined with "; "
std::string Game_SupportedList();
// The Xbox / Xbox 360 games this build plays (their own programs), the same way; "" without the Xbox cores
std::string Game_XboxList();
