// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// RetroAchievements (https://retroachievements.org) with rcheevos, RA's own library, as
// Dolphin has it (Source/Core/Core/AchievementManager.cpp): the player logs in once (the hub,
// or the Android app's settings), and every game whose disc RA knows gets its achievements
// checked against the game's memory every video field (as Dolphin), unlocks shown over the game.
//
// Softcore only (RA's "casual" mode): hardcore is for emulators RA has approved, and the
// server counts unlocks from any other program as softcore anyway. RecompArch tells RA who it
// is in its User-Agent (RecompArch/<version> (<OS>) rcheevos/<version>), as RA asks.
//
// Achievements are off while anything changes the game: enabled mods (code mods such as
// Project+ included), Gecko codes, or game options (the recipe's codes, e.g. Melee's Slippi
// ones; not those that only follow a display setting, such as widescreen); the player is told
// so when the game starts. RA's rules ask for unmodified games, and
// a modded disc isn't one RA knows anyway. TAS runs never log in.
#include <string>
#include <vector>

// ---- the account (any process): Platform_UserDir()/retroachievements.ini
struct RaAccount
{
    bool enabled = false;   // the hub's Enable RetroAchievements
    std::string user;       // the name RA gave back at login (its own spelling)
    std::string token;      // stands for the password, which isn't kept; empty: logged out
};
RaAccount Achievements_Account();
void Achievements_SetEnabled(bool on);
// Logs in with the player's password (blocking: a worker thread's call), keeping the token
// RA gives back. False with RA's message (a wrong password, no network, ...).
bool Achievements_Login(const std::string& user, const std::string& password, std::string& error);
void Achievements_Logout();
// What a login gave back, written down whole or not at all; false: it couldn't be
bool Achievements_KeepLogin(const std::string& user, const std::string& token);
// A line for the log without the player's name at RetroAchievements: the log goes into crash reports.
// displayName: as the server writes it, once it is known (nullptr before)
std::string Achievements_WithoutName(const std::string& message, const char* displayName);
// What RecompArch calls itself in RA's server calls
std::string Achievements_UserAgent();

// ---- the game process
// What in this game's setup keeps achievements off (enabled mods, Gecko codes, game options),
// one line each; empty: none. After Mods_SetLoaded and Gecko_Init.
std::vector<std::string> Achievements_Blockers();
// Logs in and loads the game's achievement set (in the background), unless achievements are
// off or something blocks them: then a notice says why. dataDir: the install (its
// disc/ra_hash.txt, or its files; a Wii disc by its disc/header.bin).
void Achievements_StartGame(const std::string& gameId, const std::string& dataDir);
// The VI, at the start of every field (the CPU thread; Dolphin's DoFrame timing): achievements tested against memory
void Achievements_OnFrame();
// The status line for the hub and the game menu ("Super Mario Sunshine: 12 of 60 unlocked");
// empty while nothing is loaded
std::string Achievements_Status();
