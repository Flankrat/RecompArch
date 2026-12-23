// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The hub's Tools > RetroAchievements window: Enable RetroAchievements, log in / log out
// (achievements/achievements.h). Drawn every frame while open; closing it clears open.
void AchievementsUI_Draw(bool& open);
// A line for the Mods page and a game's options, while RetroAchievements is on and logged in: the
// player is told that achievements can't be earned with mods, codes or game options on.
void AchievementsUI_ModsNote();
