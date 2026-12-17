// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// The Mods page: mod folders and their load order, GameBanana downloads, code-mod builds and
// the Gecko codes view (mods_ui.cpp). Everything here runs on the UI thread.
#include "settings_ui.h"
#include <filesystem>
#include <string>
#include <vector>

// Display titles of the mods that are on and meant for the current release, in load order.
std::vector<std::string> ModsUI_ActiveMods();

// Folders of the code mods that are on for the current release, in load order: the set a
// build of the game's code is made with.
std::vector<std::filesystem::path> ModsUI_CodeMods();

// Draws the page for one frame. True when the mod setup changed this frame (g_config.mods is
// already updated then). help gets the explanation of the item under the cursor, or nullptr.
bool ModsUI_Draw(SettingsHost host, const char*& help);

// The release the page works for (either may be empty); rescans the mods folder.
void ModsUI_SetRelease(const std::string& gameId, const std::string& dataDir);
