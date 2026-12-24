// SPDX-License-Identifier: GPL-3.0-or-later
// The names a player gives their Disney Infinity figures. Which figure a file is can't be read from it, so
// a slot shows the file's name; the player's own name takes its place. It belongs to the figure's ID, the
// first 7 bytes of the file, which stand plainly in it, so it stays when the file is renamed or moved.
// Kept in <user>/infinity_names.txt ("<ID in hex> <name>" lines), never in the figure's file, and not written
// to the log or a report.
#pragma once

#include <filesystem>
#include <string>

// A figure file's ID as 14 hex digits; "" when it can't be read or has none (all zeros)
std::string FigureNames_Id(const std::filesystem::path& figureFile);
// The player's name for the figure, or ""
std::string FigureNames_Get(const std::string& id);
// Keeps a name for it ("": forgets it). False when it couldn't be saved
bool FigureNames_Set(const std::string& id, const std::string& name);
