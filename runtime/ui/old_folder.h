// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Bringing a player's games, settings and saves over from an older RecompArch folder (the portable
// folder of the Windows zip or the Linux .tar.xz, or an AppImage's ~/.local/share/RecompArch) into
// this program's data folder. The Flatpak needs it: its data folder is new and it can't see the old
// one until the player picks it (docs/flatpak.md). Copies only: the old folder is never changed. A
// file that is already in the data folder stays as it is, except the settings files, which the old
// folder's replace (the replaced one is kept as <name>.before-import).
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>

struct OldFolderProgress
{
    std::atomic<uint64_t> done{ 0 }, total{ 0 };   // bytes
    std::atomic<bool> cancel{ false };
};

struct OldFolderResult
{
    int copied = 0;        // files copied
    int kept = 0;          // files already there, left as they were
    int failed = 0;        // files that couldn't be copied
    std::string error;     // why nothing (or not everything) came over; empty: all did
};

// Whether the folder holds a RecompArch's data (its config.ini, its games or its game folder list)
bool OldFolder_Looks(const std::filesystem::path& from);
// Copies what is the player's (not the program's files, nor what can be built again)
OldFolderResult OldFolder_Import(const std::filesystem::path& from, const std::filesystem::path& to,
                                 OldFolderProgress& progress);
