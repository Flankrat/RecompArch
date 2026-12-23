// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Saves that are being written. From a file's first change until the game closes it, a copy of what it was
// before lies beside the folder of saves (<folder>/../unfinished). If the game is cut off in between (the
// player stops it and it doesn't leave by itself, it fails, the program is ended), the file gets its old
// content back: at once, or at the next start. So a save is the new one or the old one, never half of each.
#include <chrono>
#include <filesystem>
#include <vector>

namespace cafe::unfinished
{
// All but LastChange: only on the thread that does the work with files, or while there is none.
// folders: those a game may write to. Puts back what an earlier run of the program left unfinished.
void Begin(const std::vector<std::filesystem::path>& folders);
void Changes(const std::filesystem::path& file);      // before it changes for the first time, or is made
void Done(const std::filesystem::path& file);         // it is as the game wants it; also: removed, renamed
void Undo(const std::filesystem::path& file);         // it could not be written: back to what it was (a new one stays as it is)
bool End(bool cutOff);                                // true: what isn't done becomes what it was; false: it stays. Says whether there was any

void Changed();                                       // the game is saving at this moment
std::chrono::steady_clock::time_point LastChange();   // when it last did; from any thread
}
