// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "settings_ui.h"

#include <string>

// Mods > Gecko codes: the game's Gecko code list with a checkbox per code and a button that
// downloads the codes the Gecko code database has for the game (gecko_ui.cpp). help gets the
// hovered item's description.
void GeckoUI_Draw(SettingsHost host, const std::string& gameId, std::string& help);
