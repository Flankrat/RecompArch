// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// What a console's row says about a disc (rom_games.h RomConsole::disc). Header only: a console's own row includes it, and the
// installer and the tests compile that row without the console.
#include "disc/disc_files.h"

#include <cstdint>
#include <string>
#include <vector>

struct RomDisc
{
    std::string title;              // the disc's own name; "": none
    // One of several discs of a game: `set` is the same for all of them and for no other game's, number counts from 1
    std::string set;
    int number = 1, count = 1;      // count 0: one of several, but the disc doesn't say of how many
    // The disc itself can't say reliably which one of a game's discs it is: then "(Disc 2)" in the file's name, or in its folder's, goes first
    bool numberInName = false;
    // The disc's main program, in the form the console's build step takes a file (tools/build_rom_code.py `recompile`)
    std::vector<uint8_t> program;
    // It is this console's disc, but can't be played: why, for the player, without a full stop
    std::string refuse;
    // It can be played, but there is something the player should know: a whole sentence, shown once it is installed
    std::string note;
};

// Code that a disc only gives an address for (Saturn, Dreamcast), as an ELF file with one part, which such a console's build step
// reads anyway. machine: ELF's number of the processor (42: SuperH)
inline std::vector<uint8_t> DiscProgram_Elf(uint16_t machine, bool bigEndian, uint32_t address, uint32_t entry, const std::vector<uint8_t>& code)
{
    constexpr uint32_t kHead = 52, kPart = 32;
    std::vector<uint8_t> out = { 0x7F, 'E', 'L', 'F', 1, uint8_t(bigEndian ? 2 : 1), 1 };
    out.resize(16);
    const auto put = [&](uint32_t v, int bytes) {
        for (int i = 0; i < bytes; i++) out.push_back(uint8_t(v >> 8 * (bigEndian ? bytes - 1 - i : i)));
    };
    put(2, 2), put(machine, 2), put(1, 4), put(entry, 4), put(kHead, 4), put(0, 4), put(0, 4);           // a finished program; its parts' list
    put(kHead, 2), put(kPart, 2), put(1, 2), put(40, 2), put(0, 2), put(0, 2);                           // one part, no sections
    const uint32_t size = uint32_t(code.size());
    put(1, 4), put(kHead + kPart, 4), put(address, 4), put(address, 4), put(size, 4), put(size, 4), put(7, 4), put(4, 4);
    out.insert(out.end(), code.begin(), code.end());
    return out;
}
