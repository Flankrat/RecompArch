// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Time for a save to be ended, and a copy of the last whole one, for the console families that write their
// saves themselves (the original Xbox, the Xbox 360: their libraries write straight into the save's own
// files, and the program ends while the game still runs). Done here, beside them, so that libraries
// players have already built are covered too.
//
// The game's saves are only ever READ here: nothing of this puts back, removes, moves or writes anything
// in their folder. What it does:
//  - Stop (also closing the window or the hub) and a reset in place wait until the game has written
//    nothing for a second, 2 s at most.
//  - <game folder>/save_backups/last_whole_save/ holds copies of all save files: `newest` and `older`.
//    One is made after each save, when a second went by without a change.
//  - A session cut off in the middle of a save (a kill, a crash, no power): the next start says so, and
//    puts the last whole copy under a name of its own, `before_cut_off`, where it stays until the next
//    such case. The player takes it from there by hand (docs/players/saves.md).
// A file that changes all the time (a log, statistics) counts neither as a save in work nor as cut off.
#include <filesystem>
#include <string>

struct SaveGuardGame
{
    std::string family;              // "xbox" or "x360" (save_backup.h: which files are its saves); others: { saves } as it is
    std::filesystem::path saves;     // the saves folder
    std::filesystem::path install;   // the Xbox's installed game (SaveBackup_XboxParts)
    std::filesystem::path old;       // the Xbox 360's older place (SaveBackup_X360Parts)
    bool (*paused)() = nullptr;      // the game stands still now: its rest says nothing
    void (*resume)() = nullptr;      // lets it run on, to end its save
};

// Before the game runs. Returns the folder with the last whole copy when the last session was cut off in the
// middle of a save (tell the player), else an empty path. For a second start of a game that already runs only
// SaveGuard_Wait does something.
std::filesystem::path SaveGuard_Start(const std::filesystem::path& gameFolder, const SaveGuardGame& game);

// Before the program ends or the game is reset in place, while it still runs: returns when its save is through,
// after 2 s at most. False: it wasn't (don't reset then; end the game instead)
bool SaveGuard_Wait();

// Whether the game seems to be saving at this moment: it wrote to a save less than a second ago. Never waits
bool SaveGuard_Busy();

// The game's own end, by itself or after a Stop: nothing was cut off, unless the last wait said so
void SaveGuard_Ended();

// Test aid: when set and it returns true, a copy fails there as if the disk were full
inline bool (*g_saveGuardFailCopy)() = nullptr;
