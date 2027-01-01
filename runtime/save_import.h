// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Bringing saves in from elsewhere (Dolphin's Memory Card Manager import and its Wii save
// import), into a game's own saves: <game folder>/nand/.
//   GameCube: one save (.gci, .gcs, .sav), a folder of them (Dolphin's GCI folders), or a
//             memory card image (Dolphin's MemoryCardA.USA.raw, .gcp, .mci) whose saves of this
//             game are taken. They become .gci files in nand/memcard/<region>/Card A, which is
//             how this program keeps memory card saves (hw/gci_folder.h).
//   Wii:      Dolphin's save folder of the game (Wii/title/00010000/<id in hex>/data, 00010004 for a
//             disc that also installs a channel: install/wii_title.h; or the
//             title folder above it, or Dolphin's whole user folder), copied into the same place
//             in nand/. Not the Wii's own SD-card exports (data.bin): those are encrypted with a
//             console key, which this program doesn't ship.
// A save that is replaced is kept next to it (".before-import"), never deleted. Only while the
// game isn't running: a running game writes its own saves back over what's imported.
#include "install/wii_title.h"
#include <filesystem>
#include <string>
#include <vector>

struct SaveImportResult
{
    int imported = 0;                  // saves (GameCube) or files (Wii) brought in
    std::vector<std::string> lines;    // what happened, one line each, for the player
    std::string error;                 // non-empty: nothing usable was found
    int failed = 0;                    // saves that could not be read or written (another try may work)
};

// The disc's game ID (6 characters) and whether it's a Wii disc, from an install's sys/boot.bin
bool SaveImport_DiscId(const std::filesystem::path& install, std::string& gameId, bool& wii);

SaveImportResult SaveImport_GameCube(const std::filesystem::path& source, const std::string& gameId,
                                     const std::filesystem::path& nandDir);
// titles: the disc's folder of titles in the NAND (install/wii_title.h)
SaveImportResult SaveImport_Wii(const std::filesystem::path& source, const std::string& gameId,
                                const std::filesystem::path& nandDir, const std::string& titles = kWiiDiscTitles);

// This game's saves in Dolphin's user folder on this computer (Platform_DolphinUserDir): its
// GCI folders and memory card files that hold saves of the game, or its Wii save folder.
// Each one can be passed to SaveImport_GameCube / SaveImport_Wii.
std::vector<std::filesystem::path> SaveImport_DolphinSources(const std::string& gameId, bool wii);

// ---- importing for every installed game at once, as Dolphin's Tools > Import Wii Save and
// Memory Card Manager do: whose saves they are comes from the saves themselves ----

// An installed GameCube or Wii game a save can go to
struct SaveImportGame
{
    std::string id;                   // the disc's game ID (GALE01)
    bool wii = false;
    std::string title;                // for the player ("Super Smash Bros. Melee")
    std::filesystem::path nand;       // its saves (<game folder>/nand)
    std::string titles = kWiiDiscTitles;   // a Wii game's folder of titles in there (install/wii_title.h)
};

// The installed games (one per game ID) of these installs (game/<ID> folders); titleOf names
// one by its game ID, nandOf gives its saves folder
std::vector<SaveImportGame> SaveImport_Games(const std::vector<std::filesystem::path>& installs,
                                             std::string (*titleOf)(const std::string& gameId),
                                             std::filesystem::path (*nandOf)(const std::filesystem::path& install));

// The saves of a file or folder (as SaveImport_GameCube / SaveImport_Wii take them), each into
// the installed game it belongs to. wii: Wii saves, else GameCube ones. Saves of games that
// aren't installed go into waitingDir/<the game's 4-character code>/nand, kept until the game
// is installed and first started (SaveImport_TakeWaiting); with no waitingDir they are named
// and left out.
SaveImportResult SaveImport_All(const std::filesystem::path& source, const std::vector<SaveImportGame>& games, bool wii,
                                const std::filesystem::path& waitingDir = {});

// A Wii import that the program's end cut off between its last two steps (the old save is aside, the new one is whole
// but not under its name yet) is finished; after one that got less far the old save is still there and stays. Asked before
// anything reads the game's save: at its start (SaveImport_TakeWaiting), here and in save_export.cpp
void SaveImport_Recover(const std::string& gameId, const std::filesystem::path& nandDir, const std::string& titles = kWiiDiscTitles);

// Where saves of games that aren't installed wait (SaveImport_All): <the user folder>/saves_waiting
std::filesystem::path SaveImport_WaitingDir();

// At a game's start (main.cpp, before its saves are opened): saves imported for it before it was
// installed (SaveImport_All with a waitingDir) are imported into its own saves now, the same
// way (a save already there of the same name is kept aside, never lost); the waiting folder
// is then renamed <code>.imported. Each is used once: a save that was written after the waiting one
// was put there (by the game, or by this import when the program ended before the folder had its new
// name) is never replaced by it. Returns what was brought in (0: nothing waited).
int SaveImport_TakeWaiting(const std::string& gameId, const std::filesystem::path& nandDir, const std::string& titles = kWiiDiscTitles);

// What Dolphin has on this computer of the installed games: for each game with a save there,
// its index in games and where (SaveImport_DolphinSources), for SaveImport_GameCube / _Wii
std::vector<std::pair<size_t, std::filesystem::path>> SaveImport_DolphinFound(const std::vector<SaveImportGame>& games,
                                                                             bool wii);

// The folder the game's saves are kept in, for Dolphin's "Open GameCube / Wii Save Folder":
// nand/memcard/<region>/Card A, or nand/title/<titles>/<id in hex>/data (the nand folder
// while the game has none yet)
std::filesystem::path SaveImport_SaveFolder(const SaveImportGame& game);

// What the game has saved here, for the Save Manager's list: GameCube, its memory card saves
// (.gci files in Card A); Wii, the files in its data folder. 0: none.
int SaveImport_SaveCount(const SaveImportGame& game);
