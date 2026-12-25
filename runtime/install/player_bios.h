// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The player's PlayStation BIOS file. RecompArch has its own version of the console's system (runtime/ps1/ps1_system.c), on which
// homebrew always runs, but most bought games don't start with that yet: with a BIOS file their discs start as on the console
// (runtime/ps1/ps1_play.h ps1_play_open_bios), and Play on such a disc asks for one (ui/launcher.cpp DrawBiosPrompt).
//
// Handled like the key files (player_key.h): the player picks the file, nothing searches for one, RecompArch ships none, and
// it is kept in keys/ under one name a region. Its bytes go to the console and nowhere else: never into a log, a report or a
// package (tools/check_packages.py looks for such images). Any file that looks like a BIOS is taken; which one it is, is the
// player's own business.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

inline constexpr size_t kPlayerBiosBytes = 512 * 1024;
enum class BiosRegion { America, Europe, Japan, Other };   // Other: a file that doesn't say it
struct PlayerBiosInfo
{
    BiosRegion region = BiosRegion::Other;
    std::string name;   // "America, version 4.5", "region not given"
};

// Whether these bytes can be a PlayStation BIOS: the size, and a program for its processor where the console starts. Else a
// sentence for the player
bool PlayerBios_Check(const std::vector<uint8_t>& bytes, PlayerBiosInfo& info, std::string& why);
// Checks the picked file and keeps a copy in keys/. `said`: what to tell the player, whether it was taken or not
bool PlayerBios_Add(const std::filesystem::path& file, std::string& said);
// Where the copy of a region's file is
std::filesystem::path PlayerBios_Path(BiosRegion region);
// The good files that are there
std::vector<PlayerBiosInfo> PlayerBios_Have();
// The file for a disc with these letters ("SCEA", "SCEE", "SCEI"): its region's, else one that doesn't say its region,
// else any. `said` is one line for the log. False: there is none
bool PlayerBios_Load(const std::string& letters, std::vector<uint8_t>& bytes, std::string& said);
// Whether Play on a game asks for a BIOS file first: a bought disc (its licence text's letters; "" for homebrew, which never
// uses one), none there yet, and neither "Use my BIOS file" (ps1.bios) nor the question itself (ps1.ask_bios) turned off
bool PlayerBios_Ask(const std::string& letters, bool have, const std::string& use, const std::string& ask);

// ---- The player's System Card, the card that a PC Engine or TurboGrafx-16 needs in its slot for CD games. The same rules: he
// picks the file, it is kept in keys/, and its bytes go to the console alone. CD games don't start without it, cards need none.
// Whether these bytes can be one: 256 KB, with the table of jumps at its start through which every CD game calls it
bool SystemCard_Check(const std::vector<uint8_t>& bytes, std::string& why);
bool SystemCard_Add(const std::filesystem::path& file, std::string& said);
std::filesystem::path SystemCard_Path();
bool SystemCard_Have();   // (a good one)
