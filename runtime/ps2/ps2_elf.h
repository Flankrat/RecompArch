// SPDX-License-Identifier: GPL-3.0-or-later
//
// Reading the program files on a PlayStation 2 disc. All of it works on bytes in memory and checks
// every size and offset before use: a disc image is a file from outside.
//   * the game itself: an ELF for the main processor (SLUS_xxx.xx, more .ELF files on some discs);
//   * modules for the I/O processor (.IRX): an ELF with a header of its own, whose code can go to any
//     address, a list of the functions it offers and a list of those it wants from other modules;
//   * a set of system modules a game brings along (IOPRPxxx.IMG): an archive of such modules.
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ps2
{
using Bytes = std::span<const uint8_t>;

// --- the main processor's program ---
struct Segment
{
    uint32_t address = 0;
    Bytes data;               // from the file
    uint32_t memory_size = 0; // at least data.size(); the rest starts as zero
    bool executable = false;
};
struct Program
{
    uint32_t entry = 0;
    std::vector<Segment> segments;
};
// False with a sentence for the log in `error` when this isn't a PlayStation 2 program.
bool ReadProgram(Bytes file, Program& out, std::string& error);

// --- a module for the I/O processor ---
enum class RelocKind : uint8_t
{
    Word = 2, // a whole address
    Jump = 4, // the 26-bit target of j / jal
    High = 5, // the upper half, for lui; belongs to the Low that follows
    Low = 6   // the lower half
};
struct Reloc
{
    uint32_t offset; // from the module's start
    RelocKind kind;
    uint32_t target; // the address meant, from the module's start (High and Low: of the whole pair)
};
struct Library // functions offered or wanted, by number
{
    std::string name; // at most eight letters: "sifcmd", "cdvdman"
    uint16_t version = 0;
    uint32_t table = 0; // the table's own offset
    struct Function
    {
        uint32_t number;
        uint32_t offset; // offered: the function; wanted: the two-instruction stub that calls it
    };
    std::vector<Function> functions;
};
struct Module
{
    std::string name; // "" when it has none
    uint16_t version = 0;
    uint32_t entry = 0, gp = 0;
    uint32_t text_size = 0, data_size = 0, bss_size = 0;
    std::vector<uint8_t> image; // code and data as linked for address 0 (bss not included)
    std::vector<Reloc> relocs;
    std::vector<Library> offers, wants;
};
bool ReadModule(Bytes file, Module& out, std::string& error);
// The module's code and data as they are in memory when it is loaded at `base`, zeroed bss included.
std::vector<uint8_t> PlaceModule(const Module& module, uint32_t base);

// --- an archive of modules (IOPRPxxx.IMG) ---
struct ArchiveFile
{
    std::string name;
    Bytes data;
};
bool ReadModuleArchive(Bytes file, std::vector<ArchiveFile>& out, std::string& error);

// --- which game a disc is ---
enum class DiscKind { Unknown, Ps1, Ps2 };
struct BootInfo
{
    DiscKind kind = DiscKind::Unknown;
    std::string path;    // the program as the disc's file system names it: "SLUS_203.12", "DIR/GAME.ELF"
    std::string game_id; // "SLUS-20312"; "" when the program isn't named after a serial number
    std::string version; // VER
    std::string video;   // VMODE: "NTSC", "PAL", ""
};
// From the text of the disc's SYSTEM.CNF (BOOT2 on PS2 discs, BOOT on PS1 discs).
BootInfo ReadSystemCnf(std::string_view text);
} // namespace ps2
