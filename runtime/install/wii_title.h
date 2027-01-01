// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Which folder of the NAND an installed Wii disc's saves are in: title/<this>/<the game ID's first 4 characters in hex>/data.
// It is the first half of the disc's title ID, which its title metadata (tmd.bin) names: 00010000 for nearly every disc, 00010004
// for one that also installs a channel (Mario Kart Wii, Wii Fit). The game asks the console for its title ID and saves there
// (ios/es.cpp), so whoever makes, fills or reads that folder asks here. Without a tmd.bin (an unpacked disc whose
// files were left out): 00010000, which is also what the game is told then (local_games.cpp).
#include <filesystem>
#include <fstream>
#include <string>

inline constexpr char kWiiDiscTitles[] = "00010000";
inline constexpr char kWiiChannelDiscTitles[] = "00010004";

inline std::string Wii_TitlesFolder(const std::filesystem::path& install, const std::string& gameId)
{
    std::ifstream f(install / "tmd.bin", std::ios::binary);
    unsigned char id[8] = {};
    if (!f || !f.seekg(0x18C) || !f.read((char*)id, sizeof(id))) return kWiiDiscTitles;
    if (gameId.size() < 4 || gameId.compare(0, 4, (const char*)id + 4, 4) != 0) return kWiiDiscTitles;   // (not this game's)
    return id[0] == 0 && id[1] == 1 && id[2] == 0 && id[3] == 4 ? kWiiChannelDiscTitles : kWiiDiscTitles;
}
