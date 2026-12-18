// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Gecko codes in the running game (gecko.cpp): loaded from gecko/<game ID>.ini, .txt or
// .gct next to the program, run at the start of every frame.
#include <string>

// Loads the codes for the installed release (dataDir: its install, for main.dol's code
// sections). Without code files nothing runs.
void Gecko_Init(const std::string& gameId, const std::string& dataDir);
// The codes that run (after Gecko_Init): the player's (gecko/<game ID> files), the enabled
// mods' and a modded disc's own list. RetroAchievements is off while any runs
// (achievements/achievements.h).
struct GeckoActive
{
    int player = 0, fromMods = 0;
    bool discList = false;
};
GeckoActive Gecko_Active();
// Runs every enabled code once; called by the VI at the start of each frame.
void Gecko_RunFrame();
// Where a Gecko code handler's entry is (loaded at 80001800, entry at +0xA8). Codes that
// call the handler themselves (Project+ runs it after memory setup and module loads) or
// hook a branch to it reach this address.
constexpr uint32_t kGeckoHandlerEntry = 0x800018A8;
// The game called the handler: one pass of the codes now (true), or false when there is no
// built-in code list (nothing stands in for a handler).
bool Gecko_HandlerCall();

// Game options: Gecko codes the build compiled both ways (recipe "options", tools/stage.py),
// switched while playing. These read the release being played (Region_Code); none before
// one is selected.
struct PPCGameOption;
uint32_t GameOptions_Count();
const PPCGameOption& GameOptions_Get(uint32_t i);
// as chosen: config.ini [Options], else the option's default (or the setting it follows)
bool GameOptions_IsOn(uint32_t i);
// the game sees the choice from the start of the next frame; save: write it to config.ini
// (a TAS script's switch is for that run only)
void GameOptions_Set(uint32_t i, bool on, bool save = true);

// Presets: the versions a recipe offers (Melee: Original, Slippi), each a set of options
// turned on. Applying one sets every option to it (except those that follow a setting);
// the current preset is the one the options match, or -1 (custom).
struct PPCGamePreset;
uint32_t GameOptions_PresetCount();
const PPCGamePreset& GameOptions_GetPreset(uint32_t p);
void GameOptions_ApplyPreset(uint32_t p);
int GameOptions_CurrentPreset();
