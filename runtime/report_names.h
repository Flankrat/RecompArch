// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The names a player gave their game files, kept out of crash reports.
//
// A cartridge game (install/rom_games.h) is called what its file is called, and the player names that:
// "Maximus Secret Hack (World).gb" becomes the title "Maximus Secret Hack" and the folder
// games/MaximusSecretHack. A report needs neither: the ID (the console and the file's checksum) says which
// game it is. So the ID stands there instead, in every text of the report. A disc's title comes from the
// disc or its recipe and stays.
#include <filesystem>
#include <string>
#include <vector>

struct ReportRom
{
    std::string id, title, folder;   // "GB758D6336", "Maximus Secret Hack", "MaximusSecretHack" (under games/)
};
// "Game Boy game (GB758D6336)", for such a game's ID; "" for any other
std::string ReportNames_Game(const std::string& id);
// The ones installed in the program's folder (read from there: no list of games has to be loaded)
std::vector<ReportRom> ReportNames_Installed(const std::filesystem::path& userDir);
// A text without them. Files with a console's ending that are not installed, too: "<file>.gb", and that
// name's title elsewhere in the text "<file>". What stays: a title of one or two letters outside a path, and
// file names with an ending other files have as well (.bin, .exe).
std::string ReportNames_Hide(const std::string& text, const std::vector<ReportRom>& roms);
