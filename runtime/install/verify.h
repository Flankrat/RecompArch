// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>

// Integrity checks of installed game data against the known file list of its release
// (files_<game id>.inc: path, size and SHA-1 of every file the installer writes).

enum class DataStatus
{
    Ok,
    Missing,   // nothing installed (no sys/main.dol, or for an Xbox game no release marker)
    Corrupt,   // files missing, truncated, or with the wrong content
    // another version (revision) of a supported game's disc: same game ID, but its sys/boot.bin
    // isn't the supported release's (the release's file manifest), so its code isn't the one
    // the recipe was made for and can't be built yet. Reinstalling doesn't help.
    OtherVersion,
};

struct VerifyProgress
{
    std::atomic<uint64_t> done{ 0 };    // bytes hashed
    std::atomic<uint64_t> total{ 0 };
    std::atomic<bool> cancel{ false };
};

// Every file present with the right size, and main.dol's SHA-1 (a fraction of a second).
DataStatus Install_QuickCheck(const std::filesystem::path& data, std::string& problem);
// SHA-1 of every file (reads the whole 3.3 GB). Returns Ok if canceled before a problem.
DataStatus Install_FullCheck(const std::filesystem::path& data, VerifyProgress& progress, std::string& problem);

// Which version of a game disc is installed in data, as text for a report (crash_report.cpp
// disc.txt): its game ID, disc number, revision and title (sys/boot.bin), whether it is the
// supported release, the size and SHA-1 of its code files (sys/, .dol/.rel/.rso/.sel/.elf,
// files in a rel/ folder; up to 64 MB each) next to the supported release's when they differ,
// and how its other files compare with the release's file list by size. Facts about the
// files, none of their contents; "" if nothing is installed there.
std::string Install_Fingerprint(const std::filesystem::path& data);
