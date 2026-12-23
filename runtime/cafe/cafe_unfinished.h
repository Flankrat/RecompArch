// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Saves that are being written. From a file's first change until the game closes it, a copy of what it was
// before lies beside the folder of saves (<folder>/../unfinished). If the game is cut off in between (the
// player stops it and it doesn't leave by itself, it fails, the program is ended), the file gets its old
// content back: at once, or at the next start. So a save is the new one or the old one, never half of each.
// No copy, no change: when the disk has no room for the copy, the game is told so and the file stays.
// A file the game removes is moved to where its copy would be: many games remove the old save and then write
// the new one. It is gone for good when a new file of that name is whole, when the game ends by itself, or
// after kQuiet without saving (or a save the player deleted would come back hours later): each removed file by
// itself, kept longer only while a file in its own folder is being written; at most kMostRemoved of them.
// Names are compared in any case, as the console does. A copy of a finished save that can't be removed (another
// program holds it) is marked, so the next start doesn't put it back.
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <system_error>
#include <vector>

namespace cafe::unfinished
{
// All but LastChange: only on the thread that does the work with files, or while there is none.
// folders: those a game may write to. Puts back what an earlier run of the program left unfinished.
void Begin(const std::vector<std::filesystem::path>& folders);
// Before a file changes for the first time, or is made. An error: there is no copy, so it must not change.
[[nodiscard]] std::error_code Changes(const std::filesystem::path& file);
[[nodiscard]] std::error_code Remove(const std::filesystem::path& file);    // removes it: a file, or an empty folder
void Done(const std::filesystem::path& file);         // it is as the game wants it
void Renamed(const std::filesystem::path& from, const std::filesystem::path& to);   // also all that lies within "to" now
void Undo(const std::filesystem::path& file);         // it could not be written: back to what it was (a new one stays as it is;
                                                      // an old one that can't be put back now comes back later, and isn't copied over)
void Settle();                                        // forgets removed files after kQuiet of play; before every request,
                                                      // and each second the works' thread has nothing to do
bool Within(const std::filesystem::path& file, const std::filesystem::path& folder);   // the same, or inside it (names in any case)

enum class Ended { Whole, NewOnesGone, OldOnesBack, OldOnesMissing };       // OldOnesMissing: the next start tries again
Ended End(bool cutOff);                               // true: what isn't done becomes what it was; false: it stays

uint64_t LargestFile();                               // that the disk has room for: any, but in tests of a full one

void Changed();                                       // the game is saving at this moment
std::chrono::steady_clock::time_point LastChange();   // when it last did; from any thread
void Paused(bool held);                               // while the game is paused its time stands still, also kQuiet's; from any thread
}
