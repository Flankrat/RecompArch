// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Save backups: a game's saves as they were before a play session changed them, kept in
// <game folder>/save_backups/<folder>/<date_time>/, the newest five of each folder. A save the game
// corrupted, or one lost to a crash mid-write, can then be put back by copying a backup over the
// folder it came from. Not during TAS runs (their own throwaway saves), unless
// RECOMP_TEST_SAVE_BACKUP=1 (the test of this).
//
//  - GameCube and Wii: a memory card's .gci folder (hw/exi.cpp) or a Wii title's save data
//    (ios/nand_host.cpp) is copied right before the session's first change to it.
//  - Console families in a library (the Xbox, the Xbox 360) write their saves themselves, where the
//    host can't see a change coming. So theirs are looked at when the game starts, before it runs: if
//    they differ from the newest backup, that is, the last session changed them, they are copied.
//    What is kept is the same: the saves as they were before each session that changed them.
//
// A backup is complete or it isn't there: it is copied under a name ending in ".partial", read back
// and compared with the saves, and only then gets its date as its name. A copy cut short (a crash, a
// full disk) is never taken for a backup, never pushes an older one out, and is cleared away later.
// The saves themselves are only ever read here.
#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

// Called right before a change to the saves in dir (an absolute path under the NAND root,
// ios.h IOS_NandRoot): the first call for each folder in this session backs it up; later
// calls do nothing. Thread-safe. A folder that doesn't exist yet or is empty has nothing to
// back up.
void SaveBackup_Before(const std::filesystem::path& dir);

// Where the backups go: <NAND root's parent>/save_backups (the game's folder in the hub)
std::filesystem::path SaveBackup_Root();

// ---- console families in a library ----

// A file or folder that belongs to a game's saves, and its place in the backup ("" for a folder whose
// contents are the backup's top level)
struct SavePart
{
    std::filesystem::path from;
    std::filesystem::path as;
    std::string error = {};   // not empty: what is in `from` couldn't be found out (this is why), so parts are missing
                              // from the list. Nothing is copied then: it would look like a whole backup
};

// The original Xbox's saves (xboxrecomp's kernel_path.c): everything in the saves folder but the images
// of the console's hard disk (Partition0.img to Partition5.img, about 5 GB; games' files aren't in them)
// and the caches. UDATA or TDATA still in the installed game's folder, where an older version kept
// them, are the ones in use while the saves folder has none.
std::vector<SavePart> SaveBackup_XboxParts(const std::filesystem::path& saves, const std::filesystem::path& install);
// The Xbox 360's: the saves folder (profiles, saves, achievements). While it is empty: the folder the
// game's own program kept them in before (`old`), whose contents, but its cache, are about to be moved
// there (x360_family.cpp MoveOldSaves). Downloaded packages and title updates in it are left out
// (they can be large, and are no saves).
std::vector<SavePart> SaveBackup_X360Parts(const std::filesystem::path& saves, const std::filesystem::path& old);

// Every file (its place in a copy, and the file) and folder of these parts, and their size together. False: something
// in them can't be read (error says what)
bool SaveBackup_Read(const std::vector<SavePart>& parts, std::map<std::filesystem::path, std::filesystem::path>& files,
                     std::set<std::filesystem::path>& folders, uintmax_t& bytes, std::string& error);

// Before the game runs: backs these parts up to base/<date_time>/ if they hold files and differ from the
// newest backup there. False: a backup was needed and couldn't be made (logged; the game plays anyway).
bool SaveBackup_BeforeSession(const std::vector<SavePart>& parts, const std::filesystem::path& base);
