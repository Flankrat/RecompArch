// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Takes what names the player out of a Windows minidump (a crash report's minidump.dmp).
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
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct PrivateNames
{
    std::vector<std::u16string> folders;   // the user folder, each spelling
    std::vector<std::u16string> names;     // names of the account, the profile folder, the computer
};
// This PC's
PrivateNames PrivateNames_Here();

// False (and why) when it isn't a minidump this understands: then it must not be sent
bool Minidump_MakePrivate(std::vector<uint8_t>& dump, const PrivateNames& names, std::string& error);
// The same for a file, replaced in one step; doing it again changes nothing
bool Minidump_MakePrivateFile(const std::filesystem::path& file, const PrivateNames& names, std::string& error);
