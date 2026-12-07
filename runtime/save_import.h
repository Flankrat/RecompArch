// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// Bringing saves in from elsewhere (Dolphin's Memory Card Manager import and its Wii save
// import), into a game's own saves: <game folder>/nand/.
//   GameCube: one save (.gci, .gcs, .sav), a folder of them (Dolphin's GCI folders), or a
//             memory card image (Dolphin's MemoryCardA.USA.raw, .gcp, .mci) whose saves of this
//             game are taken. They become .gci files in nand/memcard/<region>/Card A, which is
//             how this program keeps memory card saves (hw/gci_folder.h).
//   Wii:      Dolphin's save folder of the game (Wii/title/00010000/<id in hex>/data, or the
//             title folder above it, or Dolphin's whole user folder), copied into the same place
//             in nand/. Not the Wii's own SD-card exports (data.bin): those are encrypted with a
//             console key, which this program doesn't ship.
// A save that is replaced is kept next to it (".before-import"), never deleted. Only while the
// game isn't running: a running game writes its own saves back over what's imported.
#include <filesystem>
#include <string>
#include <vector>

struct SaveImportResult
{
    int imported = 0;                  // saves (GameCube) or files (Wii) brought in
    std::vector<std::string> lines;    // what happened, one line each, for the player
    std::string error;                 // non-empty: nothing usable was found
};

// The disc's game ID (6 characters) and whether it's a Wii disc, from an install's sys/boot.bin
bool SaveImport_DiscId(const std::filesystem::path& install, std::string& gameId, bool& wii);

SaveImportResult SaveImport_GameCube(const std::filesystem::path& source, const std::string& gameId,
                                     const std::filesystem::path& nandDir);
SaveImportResult SaveImport_Wii(const std::filesystem::path& source, const std::string& gameId,
                                const std::filesystem::path& nandDir);

// This game's saves in Dolphin's user folder on this computer (Platform_DolphinUserDir): its
// GCI folders and memory card files that hold saves of the game, or its Wii save folder.
// Each one can be passed to SaveImport_GameCube / SaveImport_Wii.
std::vector<std::filesystem::path> SaveImport_DolphinSources(const std::string& gameId, bool wii);
