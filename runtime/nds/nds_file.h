// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// nds_file.h: whether a .nds file can be played, asked when it is installed (install/rom_games.cpp) and
// again when it is started (nds_console.cpp): one answer for both. Only the C++ library, so that the
// installer needs nothing else of the DS.
#include <cstddef>
#include <cstdint>

namespace nds_file
{
constexpr uint64_t kLargest = 512ull << 20;    // the largest cartridge (4 Gbit); melonDS takes no more either
constexpr uint32_t kPlainMark = 0xE7FFDEFF;    // what a cartridge's plain code begins with (tools/nds_rom.py)

inline uint32_t Word(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

// A program of the game: inside the file, and loaded to memory a program can be in. melonDS copies
// it without asking, so a damaged file is stopped here.
inline bool ProgramFits(const uint8_t* rom, uint64_t fileSize, size_t header, bool second)
{
    const uint64_t offset = Word(rom + header), entry = Word(rom + header + 4), to = Word(rom + header + 8), size = Word(rom + header + 12);
    if (offset < 0x200 || offset % 4 || to % 4 || offset + size > fileSize) return false;
    const auto in = [&](uint64_t from, uint64_t end) { return to >= from && to + size <= end && entry >= from && entry < end; };
    return in(0x02000000, 0x02400000) || (second && in(0x037F8000, 0x03810000));
}

// The first 2 KB of a cartridge game's code can be encrypted. The same rule as tools/nds_rom.py's
// secure_area, which says why: marks, homebrew's game codes, then how evenly the bytes are spread.
inline bool LooksEncrypted(const uint8_t* rom)
{
    constexpr uint32_t kSize = 0x800;
    const uint32_t at = Word(rom + 0x20), gameCode = Word(rom + 0x0C);
    if (at < 0x4000 || at >= 0x8000 || Word(rom + 0x2C) < kSize) return false;
    const uint32_t a = Word(rom + at), b = Word(rom + at + 4);
    if ((a == kPlainMark && b == kPlainMark) || (a == 0 && b == 0) || gameCode == 0 || gameCode == 0x23232323) return false;   // ("####")
    uint32_t count[256] = {}, pairs = 0;
    for (uint32_t i = 0; i < kSize; i++) count[rom[at + i]]++;
    for (const uint32_t n : count) pairs += n * (n - (n ? 1 : 0));
    return pairs * 256.0 < 1.2 * kSize * (kSize - 1);
}

// Why this file can't be played, in words for the player; nullptr: it can. rom: at least the first
// min(fileSize, 0x8800) bytes of it (nothing behind them is looked at)
inline const char* WhyNot(const uint8_t* rom, uint64_t fileSize)
{
    if (fileSize < 0x1000 || fileSize > kLargest) return "This isn't a Nintendo DS game file.";
    if (rom[0x12] == 3) return "This game needs a Nintendo DSi, which RecompArch can't play yet.";
    // (0x80: how much of the cartridge the game uses. A file may be shorter than the cartridge, not than this)
    if (const uint32_t used = Word(rom + 0x80); used > fileSize && used <= kLargest) return "This game file is cut off: part of the game is missing.";
    if (!ProgramFits(rom, fileSize, 0x20, false) || !ProgramFits(rom, fileSize, 0x30, true)) return "This game file is damaged, or it isn't a Nintendo DS game.";
    return LooksEncrypted(rom) ? "This game file looks encrypted and can't be used." : nullptr;
}
}   // namespace nds_file
