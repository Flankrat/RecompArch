// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What builds leave next to a game about what they found, so that the hub doesn't ask for a build
// that can't change anything. Header only, so that tools/gamedll_test can use it without the runtime.
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

// The line in module_dump/<ID>/pending.txt that says what the dump was saved for: the address of
// the code the game loaded, and the program's version (a newer one's tools may be able to use it)
inline std::string BuildNotes_DumpMade(uint32_t addr, std::string_view version)
{
    return std::format("made: {:08x} {}", addr, version);
}

// Whether a build already found that it can't use a dump saved for this: tools/build_game_code.py
// mark_dumps_used then moves pending.txt's text, that line included, to unused.txt
inline bool BuildNotes_DumpUnused(const std::filesystem::path& dumpDir, const std::string& made)
{
    std::ifstream f(dumpDir / "unused.txt");
    for (std::string line; std::getline(f, line);)
    {
        while (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == made) return true;
    }
    return false;
}

// When this library's code was last made or compared with what a build would make now: the time of
// the library, or of its note <library>.verified when that is newer (tools/build_game_code.py
// write_verified: the code came out the same, so the library stayed as it was). The build gives both
// the time it began to read the game's code (read_until), so what a game left for its next build
// before that moment has been looked at, and what it saved while the build ran has not.
inline std::filesystem::file_time_type BuildNotes_LibraryTime(const std::filesystem::path& lib, std::error_code& ec)
{
    const auto built = std::filesystem::last_write_time(lib, ec);
    if (ec) return (std::filesystem::file_time_type::min)();   // (Windows' headers make min a macro)
    std::filesystem::path note = lib;
    note += ".verified";
    std::error_code none;
    const auto checked = std::filesystem::last_write_time(note, none);
    return !none && checked > built ? checked : built;
}
