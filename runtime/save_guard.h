// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A save is never left half written, for the console families that write their saves themselves (the
// original Xbox, the Xbox 360: their libraries write straight into the save's own files, and the
// program ends while the game still runs). Done here, beside them, so that libraries players have
// already built are covered too, and so are files a game changes in place and saves of several files.
//
// <game folder>/save_backups/guard/ holds two copies of the saves, `a` and `b`, `current` (which one
// is whole), `rest` (sizes and times of the saves when they were last found whole, also when no copy
// could be made of that) and `session` (a game is using these saves):
//  - While the game runs, the save files' sizes and times are looked at ten times a second. Changed:
//    a save is in work. Unchanged for a second of the game running: it is whole, and is copied.
//    A file the game has begun anew over an older one and still has open to write isn't whole, however
//    long it rests (the game may hang), until it is at least as long as the old one and 30 s have gone by
//    since the last write; one that is gone is given 3 s to come back.
//  - Stop (also closing the window or the hub): the game runs on until its save is whole, 2 s at most
//    with everything. Begun anew and not closed, or gone and not written again: not whole.
//  - A session cut off (a kill, a crash, no power, a save not whole after those 2 s): the last whole
//    copy is put back, by the hub right away or when the game starts next. What was there instead is
//    kept in guard/cut_off/ (and what was kept before that in cut_off_before/).
//  - Never an older save over a newer whole one: saves that are as `rest` says stay. When the copy can't
//    be put back before the game starts, that is given up for good: the saves stay as they are, and the
//    copy goes to save_backups/last_whole_save/.
// What it can't know: a game that rests for longer than a second in the middle of a save it makes in
// place, or for 3 s between two files of one, and is cut off in that very save. (save_backup.h's
// copies, one a session, are separate from these.)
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
    bool hub = false;                // the hub started it and calls SaveGuard_Settle when it is gone
};

// Before the game runs: puts back what a session that was cut off left half done, makes the first copy
// and watches from then on. What the player should know: saves were put back, or that couldn't be done
// and the last whole copy is in save_backups/last_whole_save.
enum SaveGuardFound { SaveGuard_Nothing = 0, SaveGuard_PutBack, SaveGuard_CopyBeside };
SaveGuardFound SaveGuard_Start(const std::filesystem::path& gameFolder, const SaveGuardGame& game);

// Before the game is reset in place: returns when its save is whole, after 2 s at most. False: it isn't, so
// don't reset (a reset would leave half a save); end the game instead.
bool SaveGuard_BeforeReset();

// Before the program ends, while the game still runs: returns when its save is whole, after 2 s at most.
// False: it wasn't; the last whole one comes back.
bool SaveGuard_Stop();

// The game's program is gone; exitCode 0: it ended by itself, so its saves are what it wants them to be.
// Nothing to do after a Stop that went well. True: saves were put back.
bool SaveGuard_Settle(const std::filesystem::path& gameFolder, int exitCode);

// Test aid: when set and it returns true, a copy fails there as if the disk were full
inline bool (*g_saveGuardFailCopy)() = nullptr;
// and, when set, is called right before the saves are copied
inline void (*g_saveGuardBeforeCopy)() = nullptr;
// and for how long a file begun anew and never closed isn't taken for whole (ms of the game running, from its last write)
inline int g_saveGuardAnewMs = 30000;
