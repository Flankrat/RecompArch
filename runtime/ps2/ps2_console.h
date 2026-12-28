// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The PlayStation 2's row in the hub (runtime/install/library_consoles.h): its family is the library recomparch_ps2 (ps2_family.cpp).
#include "install/library_consoles.h"
#include "install/rom_disc.h"

#include <cstring>

// A PlayStation 2 program file: an ELF of 32 bits, little-endian, that can be run (type 2), for MIPS. The PSP's are the same but for the
// kind of processor in e_flags: the PlayStation 2's names its own (0x00920000, the R5900), the PSP's its own (0x00A20000).
inline bool Ps2Start(const uint8_t* first, size_t size)
{
    const auto word = [&](size_t at) { return first[at] | first[at + 1] << 8 | first[at + 2] << 16 | (uint32_t)first[at + 3] << 24; };
    return size >= 52 && std::memcmp(first, "\x7F" "ELF\1\1", 6) == 0 && word(16) == (2u | 8u << 16) && (word(36) & 0x00FF0000) == 0x00920000;
}
inline bool IsPs2(const uint8_t* rom, size_t size, std::string& title)
{
    title.clear(); // (a program file doesn't name itself)
    return Ps2Start(rom, size);
}

// ---- Discs: a text file, SYSTEM.CNF, names the program in a line "BOOT2 = cdrom0:\SLUS_203.12;1". (A PlayStation 1 disc's says BOOT; the
// same facts as in ps2_elf.h, ReadSystemCnf, which the player's side uses.) The name between the colon and the semicolon, or "".
inline std::string Ps2BootFile(const std::vector<uint8_t>& cnf)
{
    const std::string text(cnf.begin(), cnf.end());
    for (size_t at = 0; at < text.size();)
    {
        const size_t end = std::min(text.find_first_of("\r\n", at), text.size());
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        const size_t equals = line.find('='), first = line.find_first_not_of(" \t");
        if (equals == std::string::npos) continue;
        std::string key = line.substr(first, equals - first);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
        for (char& c : key)
            if (c >= 'a' && c <= 'z') c = char(c - 32);
        if (key != "BOOT2") continue;
        const size_t colon = line.find(':', equals), from = line.find_first_not_of(" \t\\/", colon == std::string::npos ? equals + 1 : colon + 1);
        return from == std::string::npos ? "" : line.substr(from, line.find_first_of("; \t", from) - from);
    }
    return {};
}
inline bool Ps2Disc(DiscSource& disc, RomDisc& out)
{
    DiscFile file;
    std::vector<uint8_t> text;
    if (disc.medium() == DiscMedium::GdRom || !DiscFiles_Find(disc, "SYSTEM.CNF", file) || !DiscFiles_Read(disc, file, text, 4096)) return false;
    const std::string program = Ps2BootFile(text);
    if (program.empty()) return false;
    // (a disc doesn't name itself: the file system's name is mostly a number or a leftover)
    if (!DiscFiles_Find(disc, program, file) || !DiscFiles_Read(disc, file, out.program, 32u << 20))
        out.refuse = "this PlayStation 2 disc's program (" + program + ") can't be read: its image is damaged or cut off";
    else if (!Ps2Start(out.program.data(), out.program.size()))
        out.refuse = "this PlayStation 2 disc's program (" + program + ") is not in a form that can be played: it is encrypted or damaged";
    return true;
}

inline const LibraryConsole kLibraryConsole_ps2 = {
    .rom = { .console = "ps2", .name = "PlayStation 2", .core = "core_ps2", .family = "ps2", .idPrefix = "PS2", .extensions = ".elf",
             .pads = 2, .color = { 0.20f, 0.30f, 0.80f }, .recognise = IsPs2, .unfinished = false, .starts = Ps2Start,
             .library = "recomparch_ps2",
             // (ps2_family.cpp)
             .buttons = "the D-pad and both sticks are the console's own. A is Cross, B is Circle, X is Square and Y is Triangle. "
                        "The shoulder buttons are L1 and R1, the triggers L2 and R2, the pressed sticks L3 and R3, Start is Start, "
                        "and Back is Select.",
             .disc = Ps2Disc },
    .files = "ISO, CUE, CHD, BIN, ELF",
    .noSystemFiles = "None needed: RecompArch has its own stand-in for the console's system software.",
};
