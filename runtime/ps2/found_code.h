// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch.
//
// Code that isn't in a program's file.
//
// WHAT THIS IS, IN PLAIN WORDS
// The build step translates the program file on the disc. Many bought games keep most of their code elsewhere: packed in a big data file, unpacked into
// memory while they run. The build can't see that, so it is interpreted, which is much slower. This remembers such code as it lies in memory when it is
// first run, and where it was entered. The console's family writes it beside the game at the end (found_code.bin, on the player's PC only: it is a
// part of his game), and the next build translates it too (tools/ps2/build_library.py). Translated code is compared with memory before it runs, so
// a piece that is out of date, or two pieces that take turns at one place, do no harm.
//
// Memory is kept in blocks of 64 KB. A block has several versions when other code came to the same place later.
//
// The file, all in words of 32 bits: "PS2F", 1, how many blocks; for each: its address, how many entries, the entries (addresses), its 64 KB.
#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace ps2
{
class FoundCode
{
public:
    static constexpr uint32_t RAM = 32u << 20, BLOCK = 64u << 10, FROM = 0x100000; // (below lies the system)
    // The interpreter begins at `pc`. `time`: goes up whenever the program says that there is new code (FlushCache); within one time each place is looked at once.
    void Note(uint32_t pc, const uint8_t* ram, uint8_t time)
    {
        const uint32_t at = pc & 0x1FFFFFFF;
        if (at < FROM || at >= RAM || (at & 3) || pc >> 28 == 7)
            return;
        if (seen_.empty())
            seen_.resize(RAM / 4);
        if (uint8_t& s = seen_[at / 4]; s != (uint8_t)(time % 255 + 1))
            s = (uint8_t)(time % 255 + 1), Look(at, ram);
    }
    // False: there is none, or it isn't one of ours (then nothing is taken from it).
    bool Read(const std::filesystem::path& file);
    bool Write(const std::filesystem::path& file) const; // beside it, then in its place
    // The same as a list of lines, for the hub, which offers to build a game again when this grows.
    std::string List() const;
    bool Grown() const { return grown_; } // since Read
    size_t Entries() const;

private:
    struct Version { std::vector<uint8_t> bytes; std::set<uint32_t> entries; };
    void Look(uint32_t at, const uint8_t* ram);
    static constexpr size_t MOST_VERSIONS = 8, MOST_BLOCKS = 1024;
    std::map<uint32_t, std::vector<Version>> blocks_;
    std::vector<uint8_t> seen_;
    size_t count_ = 0;
    bool grown_ = false;
};
} // namespace ps2
