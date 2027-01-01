// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Taking saves out to other programs (the other way round from save_import.h): Dolphin, and
// anything that reads Dolphin's files. RecompArch already keeps saves in Dolphin's own layouts
// (GameCube saves as .gci files, hw/gci_folder.h; Wii saves as Dolphin's NAND title folders), so
// an export writes those files where Dolphin wants them.
//
//   To a folder: laid out as Dolphin's user folder, so its contents can be copied over one:
//     GameCube  GC/<USA|EUR|JAP>/Card A/<maker>-<gamecode>-<file>.gci (Dolphin's GCI folder,
//               and the files its Memory Card Manager imports); with every game at once
//               (SaveExport_All), also GC/MemoryCardA.<region>.raw, a memory card file holding
//               all of them, as Dolphin keeps its slot A card by default.
//     Wii       Wii/title/00010000/<id in hex>/data (Dolphin's NAND; 00010004 for a disc with a channel).
//   Into Dolphin's user folder on this computer (Platform_DolphinUserDir): the Wii save into its
//   NAND; the GameCube saves into its memory card file (GC/MemoryCardA.<region>.raw, made as
//   Dolphin's default 2043-block card when there's none), as its Memory Card Manager's import
//   does, and into its GCI folder too when it has one.
// Nothing is deleted or silently overwritten: what is replaced (a file; of a Wii save its whole data
// folder, whose files belong together) is kept next to it (".before-export"). The game's own saves
// aren't touched.
#include "save_import.h"

#include <filesystem>
#include <string>
#include <vector>

struct SaveExportResult
{
    int exported = 0;                  // saves (GameCube) or files (Wii) written
    std::vector<std::string> lines;    // what happened, one line each, for the player
    std::string error;                 // non-empty: nothing was exported
    int failed = 0;                    // files that couldn't be read, written or used, each with its line
};

// One game's saves into dest (Dolphin's user folder layout)
SaveExportResult SaveExport_Game(const SaveImportGame& game, const std::filesystem::path& dest);
// Every game's saves (of the console wii says) into dest, and for GameCube a memory card file
// per region holding them all
SaveExportResult SaveExport_All(const std::vector<SaveImportGame>& games, bool wii, const std::filesystem::path& dest);
// One game's saves straight into Dolphin's user folder on this computer (error: there's none)
SaveExportResult SaveExport_ToDolphin(const SaveImportGame& game);
