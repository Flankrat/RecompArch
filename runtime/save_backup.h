// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Save backups: before a play session first changes a save folder (a GameCube memory card's
// .gci folder, hw/exi.cpp; a Wii title's save data, ios/nand_host.cpp), that folder is copied
// whole to <game folder>/save_backups/<folder>/<date_time>/, and only the newest five copies
// of each folder are kept. A save the game corrupted, or one lost to a crash mid-write, can
// then be put back by copying a backup over the folder. Not during TAS runs (their own
// throwaway saves), unless RECOMP_TEST_SAVE_BACKUP=1 (the test of this).
#include <filesystem>

// Called right before a change to the saves in dir (an absolute path under the NAND root,
// ios.h IOS_NandRoot): the first call for each folder in this session backs it up; later
// calls do nothing. Thread-safe. A folder that doesn't exist yet or is empty has nothing to
// back up.
void SaveBackup_Before(const std::filesystem::path& dir);

// Where the backups go: <NAND root's parent>/save_backups (the game's folder in the hub)
std::filesystem::path SaveBackup_Root();
