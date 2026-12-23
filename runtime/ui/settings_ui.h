// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The settings pages (general, a console's, a game's, the search) and the Mods page, drawn
// with Dear ImGui inside the launcher / hub window.
#include "../consoles.h"
#include "../settings_table.h"

#include <functional>
#include <string>
#include <vector>

// Who shows the settings: the launcher before a game runs, or the hub while it plays a game
// (InGame: the settings belong to the game being played, so changes reach it at once and
// the ones that need a restart offer one).
enum class SettingsHost
{
    Launcher,
    InGame,
};

// A general page of the Settings window: its rows of settings_table.h for the global file, then more() (the
// buttons to the windows that belong there), with the same help line.
void SettingsUI_DrawGeneral(SettingsHost host, SettingsPage page, const std::function<void()>& more);
// A console's page (ui_console.h g_uiConsole, its file in use), the settings of the chosen game (its file in
// use), and the settings found by the words typed in the Settings window (the global file in use): the same rows
void SettingsUI_DrawConsole(SettingsHost host);
void SettingsUI_DrawGame(SettingsHost host);
void SettingsUI_DrawSearch(SettingsHost host, const char* words);
// The console whose page a row or button asked for since the last call ("": none)
std::string SettingsUI_TakeConsole();
// The keyboard's and controller's cursor goes to the first setting of the page drawn next
void SettingsUI_EnterPage();
// Saves the settings in use and remembers when that didn't work (SettingsUI_NotSaved)
bool SettingsUI_Save();
// The settings file the last change couldn't be written to ("": it was saved)
const std::string& SettingsUI_NotSaved();
// Whether a console has settings of its own
bool SettingsUI_ConsoleDiffers(const ConsoleInfo& c);
// The Mods page alone, with the same help line.
void SettingsUI_DrawMods(SettingsHost host);
// A gamepad shortcut for switching tabs: the new index, or -1 when no button was pressed.
// outer: the shoulder buttons (an outer tab bar), else the triggers (an inner one).
int SettingsUI_PadTab(int selected, int count, bool outer);
// A tab item that can also be selected from code (index == pick, or select). True while open;
// the caller then ends it with ImGui::EndTabItem().
bool SettingsUI_TabItem(const char* name, int index, int pick, bool select = false);
// Whether the player asked to restart the game for a setting (cleared by the call).
bool SettingsUI_TakeRestartRequest();
// Called after every saved change (the hub passes the settings on to the game it plays).
void SettingsUI_SetLiveHook(void (*hook)());
// The installed release the Mods page and game options are for.
void SettingsUI_SetRelease(const std::string& gameId, const std::string& dataDir);
// The mods switched on for that release, in load order.
std::vector<std::string> SettingsUI_ActiveMods();
// A combo picking one of the game's version presets (nothing when it has none).
void SettingsUI_DrawVersionPicker();
// Draws the program's version text, aligned to the right end of the current ImGui line.
void SettingsUI_DrawVersion();
// Adds ImGui's own font when none was added, then merges the system's fallback fonts into
// it (Chinese, Japanese, Korean text in mod names).
void SettingsUI_AddFallbackFonts();
// The UI's colours, rounding and spacing.
void SettingsUI_ApplyStyle();
