// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The Mods page: mod folders and their load order, GameBanana downloads, code-mod builds and
// the Gecko codes view (mods_ui.cpp). Everything here runs on the UI thread.
#include "settings_ui.h"
#include <filesystem>
#include <string>
#include <vector>

// Display titles of the mods that are on and meant for the current release, in load order.
std::vector<std::string> ModsUI_ActiveMods();

// Load-ordered folder paths of switched-on code mods that apply to the current release;
// a game-code build always uses exactly this list.
std::vector<std::filesystem::path> ModsUI_CodeMods();

// One frame of the tab. Returns true if the mod setup changed during it, with g_config.mods
// written beforehand; help is set to the explanation of the item under the mouse, or of the focused
// item while the keyboard/controller cursor shows, else nullptr.
bool ModsUI_Draw(SettingsHost host, const char*& help);

// The release the page works for (either may be empty); rescans the mods folder.
void ModsUI_SetRelease(const std::string& gameId, const std::string& dataDir);
