// SPDX-License-Identifier: GPL-3.0-or-later
// ps3_file.h: reads a PlayStation 3 program file (stage 1 of the PS3 family; no game needed).
//
// WHAT IT TAKES
// A program that is already a plain ELF file: the game's main program (64-bit PowerPC), one of its
// library modules (PRX) or a program for the SPUs, the console's small vector processors.
//
// WHAT IT REFUSES
// Everything that is still in one of the console's protected containers. RecompArch ships no keys, and
// this reader has no code that opens protected files and must not get any (project rule). It
// recognises such a file by its first bytes only, so that the player gets a clear sentence.
//
// The file comes from the player's disk and may be damaged, so nothing in it is trusted: every
// offset and size is checked against the file before it is used.
//
// Sources: the public ELF-32 / ELF-64 formats and the 64-bit PowerPC ELF ABI; for the PS3's own
// numbers (a module's file type 0xFFA4, SPU programs being machine 23) the free, MIT-licensed
// PSL1GHT development kit (commit fa567ec, tools/prxgen/build.c). No code was taken from it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ps3
{
constexpr uint32_t kLocalStoreSize = 256 * 1024; // an SPU's own memory

enum class FileKind
{
    PpuProgram, // the game's main program
    PpuModule,  // a library module (PRX)
    SpuProgram, // a program for the SPUs
};

// Why a file was refused; the sentence for the player is in ReadResult::message
enum class Refusal
{
    None,
    Protected,   // a protected container: never opened here
    NotAProgram, // something else altogether
    WrongMachine,
    Damaged,     // starts like a program, but its numbers don't fit the file
};

struct Segment
{
    uint32_t type = 0;
    uint32_t flags = 0; // 1 execute, 2 write, 4 read (ELF's)
    uint64_t file_offset = 0;
    uint64_t address = 0;
    uint64_t file_size = 0;
    uint64_t memory_size = 0;
};

constexpr uint32_t kSegmentLoad = 1;
constexpr uint32_t kSegmentExecute = 1;

struct ProgramFile
{
    FileKind kind = FileKind::PpuProgram;
    // PPU: the address the file names is a function descriptor (two 32-bit words: where the code
    // is, and the value of register 2, the "table of contents"; some homebrew has two 64-bit ones).
    // Both are read out here.
    // SPU: `entry` is the local-store address of the first instruction. A module has no entry.
    uint64_t entry_descriptor = 0;
    uint32_t entry = 0;
    uint32_t toc = 0;
    std::vector<Segment> segments; // in file order, all types
};

struct ReadResult
{
    Refusal refusal = Refusal::None;
    std::string message; // empty when the file was read; else a sentence for the player
    explicit operator bool() const { return refusal == Refusal::None; }
};

ReadResult ReadProgram(const uint8_t* data, size_t size, ProgramFile& out);

// Copies an SPU program into a cleared local store of kLocalStoreSize bytes. `program` must come
// from ReadProgram on the same bytes.
void LoadSpuProgram(const uint8_t* data, const ProgramFile& program, uint8_t* local_store);

// SPU programs stored whole inside another file (the main program, a module, a data file). Those
// can be found, and so compiled, before the game ever runs.
struct EmbeddedSpuProgram
{
    size_t offset = 0;
    size_t size = 0; // up to the end of its last segment or header table
    uint32_t entry = 0;
};
std::vector<EmbeddedSpuProgram> FindSpuPrograms(const uint8_t* data, size_t size);
} // namespace ps3
