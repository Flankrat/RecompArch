// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// A program that was renamed takes over what its old name left behind, once, on its first start.
//
// Why: in December 2026 the games' standalone programs got RecompArch-based names
// (BlackKnightRecomp became RecompArch_BlackKnight, MeleeRecomp RecompArch_Melee, ...; the
// recipe's "old_app_names" keeps the old ones, CMake puts them in AppInfo::kOldNames). The
// program's name is also the name of what it writes: its data folder where that is not next to
// the exe (Linux: $XDG_DATA_HOME/<name> for an AppImage or a read-only folder;
// platform/linux/platform.cpp Platform_UserDir) and, in its data folder, its log
// (<name>.log, <name>-hub.log) and its crash markers (crash_reports/<name>.<pid>.running).
// Without this, a renamed program would start with an empty data folder (saves, settings and
// installed game data seemingly gone) although the old folder is still there.
//
// The rules (the same for every file and folder): nothing is ever deleted or merged.
//   - only the old one exists:  it is renamed to the new name (one line in the log)
//   - both exist:               the old one is left as it is and the new one is used
//   - neither exists:           nothing happens (the program starts fresh as before)
// Several old names: the first one in the list that exists is taken.
// The hub (RecompArch) was never renamed: its list is empty and nothing here does anything.
#include <filesystem>
#include <string>
#include <vector>

// The names of a ";"-separated list (AppInfo::kOldNames), empty entries left out
std::vector<std::string> AppRename_Names(const char* list);

// The folder parent/<newName>: when it does not exist and parent/<old> does (a folder), that
// one is renamed to it. Returns the line for the log, "" when nothing was done (also when a
// rename failed: then the line says so and the program goes on with a new folder).
std::string AppRename_MoveFolder(const std::filesystem::path& parent, const std::vector<std::string>& oldNames,
                                 const std::string& newName);

// The files in a program's data folder named after it (<old>.log, <old>-hub.log,
// crash_reports/<old>.<pid>.running): each one whose new name is free is renamed. Returns the
// line for the log, "" when nothing was done.
std::string AppRename_MoveFiles(const std::filesystem::path& dir, const std::vector<std::string>& oldNames,
                                const std::string& newName);

// Lines kept until the log is open (the data folder is found before it is): AppRename_Note
// keeps one (an empty one is ignored), AppRename_TakeNotes hands them over and forgets them.
void AppRename_Note(const std::string& line);
std::vector<std::string> AppRename_TakeNotes();
