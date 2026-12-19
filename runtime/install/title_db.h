// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Game titles by disc ID, as Dolphin's Core/TitleDatabase: GameTDB's lists (data/titles/
// wiitdb-<language>.txt, the files Dolphin ships in Data/Sys, built into the program by
// cmake/titles.cmake), and a list of the player's own in the user folder's Load/wiitdb.txt
// (else Load/titles.txt), which comes first. Each line is "ID = Title". A disc's header only
// has its internal name ("AnimalCrossing", "ZELDA OCARINA MULTI PACK"); these give the name
// players know ("Animal Crossing").

#include <filesystem>
#include <string>

// The language whose list is looked in first (config.h language, Wii IPL.LNG numbering: 0 ja,
// 1 en, 2 de, 3 fr, 4 es, 5 it, 6 nl), and the user folder (its Load/wiitdb.txt). Set once
// the settings are loaded; until then English and no list of the player's.
void TitleDb_Setup(int language, const std::filesystem::path& userDir);

// The title of the disc with this game ID (6 letters), "" if no list has it. As Dolphin's
// GetTitleName: the player's list, then the language's (Japanese for an NTSC-J disc, Korean
// for an NTSC-K Wii disc, else the setting with Japanese read as English, as Dolphin's
// GetLanguageAdjustedForRegion), then English.
std::string TitleDb_Name(const std::string& gameId);
