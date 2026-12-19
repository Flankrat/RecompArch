// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The program's own file and folder picker on Linux (file_picker.cpp), for a desktop without
// a file dialog SDL can use (no xdg-desktop-portal, no zenity).
#include <filesystem>
#include <string>
#include <vector>

// Shows the picker, starting in the home folder; blocks until the player chooses or cancels.
// exts: the file extensions to list, lower case without the dot (empty or "*": every file);
// folder: choose a folder instead of a file. False: canceled, or no window could be made
// (then noWindow is set).
bool FilePicker_Run(std::filesystem::path& out, const std::string& title, const std::vector<std::string>& exts,
                    bool folder, bool& noWindow);
