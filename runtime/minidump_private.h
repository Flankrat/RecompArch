// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Takes what names the player out of a crash report: out of its texts (logs, config.ini, report.txt) and out of
// a Windows minidump (minidump.dmp).
//
// Windows writes the full path of every loaded file into it, so a program kept in the user folder put
// the account's name there; and the threads' stacks, which it copies as they are, can hold paths too.
// After this:
//  * the lists of loaded and unloaded files, and the names of their debug files, hold file names only
//    (files of Windows itself keep their path: it names nobody, and tells a crash's reader what is
//    the system's). Whoever reads the dump finds functions by the files' debug IDs, which stay;
//  * everywhere else in the file: the user folder in any spelling (long or short 8.3 form, either
//    separator, any letter case; UTF-16, UTF-8 or the system's code pages), any other <drive>:\Users\
//    <name>, and the account's, profile folder's and computer's names are overwritten with '~',
//    character for character: nothing moves, so every offset in the file still fits.
// What can remain: a name cut off in the middle (the rest of an old, partly overwritten string), and a
// very short name standing alone (under 4 letters, under 6 in 8-bit text), which could just as well be
// numbers.
//
// A text can change its length, so there the user folder becomes "~" and every other name "<user>": the same
// folders and names as above, in any letter case, and the folder of anybody under Users or home, whatever
// stands before it (C:\, \Device\HarddiskVolume3\, \\PC\, /c/, /mnt/c/) and also as an address writes it
// (C%3A%5CUsers%5C). What stays: names that name nobody and are ordinary words in a log ("user", "deck"), a
// name of one or two letters outside its folder, one of three standing alone in another case (Max, "max 8
// threads"), and a name inside a longer word.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct PrivateNames
{
    std::vector<std::u16string> folders;   // the user folder, each spelling
    std::vector<std::u16string> names;     // names of the account, the profile folder, the computer
};
// This computer's
PrivateNames PrivateNames_Here();

// False (and why) when it isn't a minidump this understands: then it must not be sent
bool Minidump_MakePrivate(std::vector<uint8_t>& dump, const PrivateNames& names, std::string& error);
// The same for a file, replaced in one step; doing it again changes nothing
bool Minidump_MakePrivateFile(const std::filesystem::path& file, const PrivateNames& names, std::string& error);

// The same for text (UTF-8, or the system's code pages); doing it again changes nothing
std::string Text_MakePrivate(const std::string& text, const PrivateNames& names);
// False (and why) when the file can't be read or replaced: then it must not be sent
bool Text_MakePrivateFile(const std::filesystem::path& file, const PrivateNames& names, std::string& error);
