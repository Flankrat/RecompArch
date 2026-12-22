// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Bringing a player's games, settings and saves over from an older RecompArch folder (the portable
// folder of the Windows zip or the Linux .tar.xz, or an AppImage's ~/.local/share/RecompArch) into
// this program's data folder. The Flatpak needs it: its data folder is new and it can't see the old
// one until the player picks it (docs/flatpak.md). Copies only: the old folder is never changed.
//
// What is already in the data folder stays as it is:
//   saves      decided per save, never per file (a Wii title's data folder, a GameCube memory card, an
//              Xbox game's saves folder...): one that is here is left whole, so no save is ever made of
//              two. A save comes over whole or not at all, and one left out is named.
//   settings   the old folder's settings files replace the ones here once (the replaced one is kept as
//              <name>.before-import)
//   the rest   per file
// What can't be read, and links that lead nowhere, are named too: `notes` never misses something.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct OldFolderProgress
{
    std::atomic<uint64_t> done{ 0 }, total{ 0 };   // bytes to copy (what is already here doesn't count)
    std::atomic<bool> cancel{ false };
};

struct OldFolderResult
{
    int copied = 0;                   // files copied
    int kept = 0;                     // files already there, left as they were
    int failed = 0;                   // files, folders, links and whole saves that couldn't be copied
    int savesLeft = 0;                // saves left out because this program has its own
    std::vector<std::string> notes;   // one line for each failed, for each save left out and for settings that stay
    std::string error;                // why nothing came over, or that something failed or was stopped
};

// Whether the folder holds a RecompArch's data (its config.ini, its games or its game folder list)
bool OldFolder_Looks(const std::filesystem::path& from);
// Copies what is the player's (not the program's files, nor what can be built again).
// gameRunning: a game is being played from this data folder, whose saves and settings may change at
// any moment: nothing is copied then.
OldFolderResult OldFolder_Import(const std::filesystem::path& from, const std::filesystem::path& to,
                                 OldFolderProgress& progress, bool gameRunning);
