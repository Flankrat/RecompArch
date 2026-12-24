// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Checks an installed game against the file manifest of its release (releases.h): a quick
// check (sizes and the executable's hash) when the launcher starts, and a full check that
// hashes every file (the launcher's "Check all game files", recomparch_install --verify).
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>

enum class DataStatus
{
    Ok,
    // nothing installed: the game's executable isn't there
    Missing,
    // installed, but files are missing, have the wrong size or the wrong contents
    Corrupt,
    // another version (revision) of a supported game's disc: same game ID, but its sys/boot.bin
    // isn't the supported release's (the release's file manifest), so its code isn't the one
    // the recipe was made for and can't be built yet. Reinstalling doesn't help.
    OtherVersion,
};

struct VerifyProgress
{
    std::atomic<uint64_t> done{ 0 };      // bytes hashed so far
    std::atomic<uint64_t> total{ 0 };     // bytes to hash in all
    std::atomic<bool> cancel{ false };    // set by the caller to stop the check
};

// Fast check of installed data: is a game there, is it a supported release, do the file
// sizes match the manifest and is the executable the exact one. problem says what is wrong.
DataStatus Install_QuickCheck(const std::filesystem::path& data, std::string& problem);
// The quick check, then the SHA-1 of every file in the manifest (slow: reads the whole game). A small console's game is
// its one file, always read, also when the quick check knows it by its size and time.
// progress counts the bytes hashed; a cancel stops it.
DataStatus Install_FullCheck(const std::filesystem::path& data, VerifyProgress& progress, std::string& problem);

// Which version of a game disc is installed in data, as text for a report (crash_report.cpp
// disc.txt): its game ID, disc number, revision and title (sys/boot.bin), whether it is the
// supported release, the size and SHA-1 of its code files (sys/, .dol/.rel/.rso/.sel/.elf,
// files in a rel/ folder; up to 64 MB each) next to the supported release's when they differ,
// and how its other files compare with the release's file list by size. Facts about the
// files, none of their contents; "" if nothing is installed there.
std::string Install_Fingerprint(const std::filesystem::path& data);
