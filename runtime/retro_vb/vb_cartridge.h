// SPDX-License-Identifier: GPL-3.0-or-later
// vb_cartridge.h: whether a file is a Virtual Boy cartridge, and the name in it. For the family and for the hub's list of games
// (install/rom_games.cpp), which only need this one header.
//
// The file has no mark. What every cartridge has: a size that is a power of two (the console repeats it through its address
// space), and at its end, 16 bytes before the last, the first instructions the processor runs. There is no room there for
// more than a jump, so there must be one. No text passes for that: the jumps' bytes are no letters, and ".vb" is also what
// Visual Basic calls its files. The name lies 544 bytes before the end (Sacred Tech Scroll, "Game Pak ROM header").
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace vb
{

constexpr size_t kSmallestCartridge = 1024, kLargestCartridge = size_t(1) << 24;

inline bool IsCartridge(const uint8_t* rom, size_t size)
{
    if (!rom || size < kSmallestCartridge || size > kLargestCartridge || (size & (size - 1))) return false;
    for (size_t at = size - 16; at < size;)
    {
        const unsigned h = rom[at] | (unsigned)rom[at + 1] << 8, op = h >> 10;
        if (h >> 13 == 4 && (h >> 9 & 15) != 13) return true;        // a branch, but for the one that never does
        if (op == 0x06) return true;                                 // JMP
        if (op == 0x2A || op == 0x2B) return at + 4 <= size;         // JR, JAL
        if (op == 0x1B || op == 0x32 || op == 0x36) return false;    // no instruction at all
        if (op == 0x18 || op == 0x19 || op == 0x1A) return false;    // TRAP, RETI, HALT: nothing to start with
        at += op >= 0x28 ? 4 : 2;
    }
    return false;
}

// Whether these first bytes of a file are plain text: letters (UTF-8 has no F8 to FF), line ends and tabs, nothing else. No
// program is, and neither is empty cartridge memory.
inline bool IsText(const uint8_t* start, size_t size)
{
    for (size_t i = 0; i < size; i++)
        if ((start[i] < 0x20 && start[i] != '\t' && start[i] != '\r' && start[i] != '\n') || start[i] == 0x7F || start[i] >= 0xF8) return false;
    return size > 0;
}

// The name in the cartridge, "" when it isn't plain letters (Japanese ones are in Shift JIS)
inline std::string CartridgeTitle(const uint8_t* rom, size_t size)
{
    std::string title;
    for (size_t i = size - 544; i < size - 544 + 20 && rom[i]; i++)
    {
        if (rom[i] < 0x20 || rom[i] > 0x7E) return "";
        title += (char)rom[i];
    }
    while (!title.empty() && title.back() == ' ') title.pop_back();
    return title;
}

} // namespace vb
