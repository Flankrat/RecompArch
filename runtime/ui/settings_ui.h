// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <string>
#include <vector>

// Settings panel of the launcher / hub (Dear ImGui). Every change is written to config.ini
// at once. While the hub plays a game with these settings (host InGame), the game takes over
// what can change while playing (hub_link.h) and the others ask whether to restart it.
enum class SettingsHost
{
    Launcher,
    InGame,   // the hub, with the settings of the game it plays (hub_game.h)
};

void SettingsUI_Draw(SettingsHost host);
// The Mods section (its own tab next to the settings in the launcher and in game).
void SettingsUI_DrawMods(SettingsHost host);
// Controller tab switching: LB/RB step through the top tabs (outer), LT/RT through the tabs
// inside a page. Call before the tab bar with the tab selected last frame; returns the tab
// to select now, or -1.
int SettingsUI_PadTab(int selected, int count, bool outer);
// BeginTabItem that selects the tab when index == pick (from SettingsUI_PadTab, or a test
// aid when select is set) and then moves the controller/keyboard focus onto it. A tab the
// D-pad/arrow keys move onto is selected as well.
bool SettingsUI_TabItem(const char* name, int index, int pick, bool select = false);
// The player confirmed "Restart the game?" (the hub starts the game again: hub_game.h).
bool SettingsUI_TakeRestartRequest();
// The hub: called after every saved change (it passes them to the game it plays, hub_game.h)
void SettingsUI_SetLiveHook(void (*hook)());

// The installed release (game ID and data folder) the Mods section checks mods against
// (mod.ini "releases", the disc's files for installs); rescans the mods folder.
void SettingsUI_SetRelease(const std::string& gameId, const std::string& dataDir);
// Titles of the mods that load with the current settings, in load order.
std::vector<std::string> SettingsUI_ActiveMods();

// The game's version picker (its presets, gecko.h: Melee's Original or Slippi), with what
// the chosen one is; "Custom" once single options differ. Drawn by the launcher's Play tab
// and the Game options tab; nothing for a game without presets.
void SettingsUI_DrawVersionPicker();

// The build version, right-aligned on the current line (the bottom button row).
void SettingsUI_DrawVersion();

// Fallback fonts for text the main font lacks (CJK mod names); call after adding it.
void SettingsUI_AddFallbackFonts();

// Dark theme with Sonic-blue accents.
void SettingsUI_ApplyStyle();
