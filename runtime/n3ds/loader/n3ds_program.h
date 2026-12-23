// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Reads a Nintendo 3DS game file into the pieces the build and the runtime need: the program's
// code and data, where they go in memory, what the program asks of the system, its name, and where
// its files (RomFS) are.
//
// Only readable files. This code never decrypts anything and holds no keys, and neither may be
// added here: an encrypted file is recognised and refused with a message a player understands.
//
// Taken: .3ds/.cci (a game card's image), .cxi/.app (the game alone) and .3dsx (homebrew).
// Recognised but refused: .cia (an installable package, which carries a title key: this loader
// doesn't read past its header).
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace n3ds
{
// The file, or anything standing in for it (tests use memory)
class ByteSource
{
public:
    virtual ~ByteSource() = default;
    virtual uint64_t Size() const = 0;
    // False if any of it lies outside the file or can't be read
    virtual bool Read(uint64_t offset, void* to, size_t size) = 0;
};
class FileSource final : public ByteSource
{
public:
    explicit FileSource(const std::filesystem::path& path);
    bool IsOpen() const { return m_open; }
    uint64_t Size() const override { return m_size; }
    bool Read(uint64_t offset, void* to, size_t size) override;

private:
    std::ifstream m_file;
    uint64_t m_size = 0;
    bool m_open = false;
};

enum class FileKind { Unknown, CardImage, Program, Package, Homebrew };
// What the file says it is. Cheap: reads a few hundred bytes.
FileKind Identify(ByteSource& file);

enum class LoadStatus
{
    Ok,
    NotA3dsFile,
    Encrypted,     // refused: see above
    Package,       // a .cia
    NoProgram,     // a 3DS file without a game in it (a manual, a data-only file)
    Damaged,       // cut short, or its parts contradict each other
};
struct LoadResult
{
    LoadStatus status = LoadStatus::Ok;
    std::string message;                 // for the player, whole sentences; empty when Ok
    std::vector<std::string> warnings;   // worth a log line, didn't stop anything
    explicit operator bool() const { return status == LoadStatus::Ok; }
};

struct Segment
{
    uint32_t address = 0;
    uint32_t memorySize = 0;       // whole pages; what lies beyond the bytes is zero
    std::vector<uint8_t> bytes;
    bool Contains(uint32_t a) const { return a - address < memorySize; }
};
// A part of the file, for reading later
struct FileRange
{
    uint64_t offset = 0, size = 0;
};
// A code module the game loads while playing (.cro; .crs describes the main program to them)
struct Module
{
    std::string name;
    FileRange data;
};

struct Program
{
    FileKind kind = FileKind::Unknown;
    uint64_t titleId = 0;          // 0 for homebrew
    std::string productCode;       // "CTR-P-XXXX"
    uint16_t version = 0;
    std::string name, publisher;   // UTF-8, English if the game has it; empty if it says nothing
    bool newModelOnly = false;     // made for the New 3DS
    bool wants804MHz = false, wantsL2Cache = false;   // on a New 3DS

    Segment text, readOnly, data;  // (data: with the zeroed part behind it)
    uint32_t entry = 0;
    uint32_t stackSize = 0;
    uint8_t mainPriority = 0x30;   // of the first thread: 0 first, 63 last
    uint8_t mainCore = 0;
    uint8_t memoryMode = 0;        // how much memory the game gets (the system's own numbers)
    uint8_t newModelMemoryMode = 0;
    uint64_t saveDataSize = 0;
    std::vector<std::string> services;                  // the system services it may talk to
    std::array<uint32_t, 28> kernelCapabilities = {};   // as stored

    FileRange romFs;               // the file system itself (its hash tree skipped); size 0: none
    std::vector<Module> modules;   // code modules found in it
};

LoadResult Load(ByteSource& file, Program& out);

// Undoes the compression of a game's code (LZ77 written from the end backwards). False if the data
// doesn't make sense.
bool DecompressCode(const std::vector<uint8_t>& in, std::vector<uint8_t>& out);
}   // namespace n3ds
