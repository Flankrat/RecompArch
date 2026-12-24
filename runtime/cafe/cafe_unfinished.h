// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Saves that are being written. A file a game writes to is never changed under its own name: its new content goes to a
// file beside the folder of saves (<folder>/../unfinished) and takes the old one's place in one step when the game closes
// it. So whatever ends the game, and at any moment, the save is the old one or the new one, whole; what lies in
// "unfinished" is thrown away at the next start.
// - A file the game removes is only hidden from it at first: many games remove the old save and then write the new one. It
//   goes for good when a new file takes its place, when the game ends by itself, or after kQuiet without saving (or a save
//   the player deleted would come back hours later); kept longer only while a file in its own folder is being written; at
//   most kMostRemoved of them. A folder that holds such files is hidden with them.
// - A file that is changed and stays open takes its place every few seconds too (cafe_files.cpp's PlaceOpenOnes).
// - When a new save can't take its place (another program holds the old one), it is tried again; at the end it is kept beside
//   the old one, the player is told, and the next start puts it in its place (platform/save_file.h, as for every console).
// Names are compared in any case, as the console does.
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace cafe::unfinished
{
// All but LastChange: only on the thread that does the work with files, or while there is none.
// folders: those a game may write to. Throws away what an earlier run of the program left unfinished. What to tell the player
// about saves that run could not put in their place; "": nothing.
[[nodiscard]] std::string Begin(const std::vector<std::filesystem::path>& folders);

// -- what the game sees
bool IsGone(const std::filesystem::path& path);       // the game removed it, or a folder it is in
bool IsOurs(const std::filesystem::path& file);        // no file of the game's: one that lies beside a save for a moment, or is kept there
bool IsBeingMade(const std::filesystem::path& file);  // it is being written (so it is there for the game, also when it is new)
std::filesystem::path Content(const std::filesystem::path& file);           // where its content is now: the unfinished one, or itself
void AddNew(const std::filesystem::path& folder, std::vector<std::filesystem::path>& files);   // files in it that so far exist only unfinished

// -- what the game does
// Before a file changes for the first time, or is made: Content is a file of its own from now on, a copy of it (anew: an
// empty one). An error: there is none, so the game may not write.
[[nodiscard]] std::error_code Write(const std::filesystem::path& file, bool anew);
// It is as the game wants it: it takes the old one's place. stillOpen: Content stays in use, so a copy of it does
bool Finish(const std::filesystem::path& file, bool stillOpen);       // (false: it couldn't yet)
void Drop(const std::filesystem::path& file);         // it could not be written: the old one stays
bool Due(const std::filesystem::path& file, std::chrono::milliseconds each);   // being written, and that long since it last took its place
[[nodiscard]] std::error_code Remove(const std::filesystem::path& path);        // a file, or a folder with nothing in it for the game
[[nodiscard]] std::error_code Rename(const std::filesystem::path& from, const std::filesystem::path& to);
void MadeFolder(const std::filesystem::path& folder);  // (one that was removed is there again; what was in it isn't)
void Settle();                                        // forgets removed files after kQuiet of play, tries again what could not take its
                                                      // place; before every request, and each second the works' thread has nothing to do
bool Within(const std::filesystem::path& file, const std::filesystem::path& folder);   // the same, or inside it

enum class Ended { Whole, NewOnesGone, OldOnesKept, EarlierKept /* what it was when it last took its place, open */, NotSaved };     // (NotSaved: whole new ones wait beside the old ones)
Ended End(bool cutOff, std::string& why);             // cutOff: what isn't done is thrown away; else it counts as done. why: for NotSaved, what to tell the player
std::string Trouble();                                // once: what to tell the player about a save that can't take its place for some seconds now; "": nothing

std::FILE* OpenFile(const std::filesystem::path& path, const char* mode);      // so that it can be replaced while it is open, on Windows too
uint64_t LargestFile();                               // that the disk has room for: any, but in tests of a full one

// The game's time: it stands still while the game is paused, and goes on from there. From any thread
std::chrono::steady_clock::time_point Now();
void Paused(bool held);
void Stopping();                                      // the player ends the game: from now on no waiting time runs out (nothing goes for good or into its place by one); until Begin; from any thread
bool IsStopping();
void Changed();                                       // the game is saving at this moment
std::chrono::steady_clock::time_point LastChange();   // when it last did, in that time; from any thread
}
