// SPDX-License-Identifier: GPL-3.0-or-later
// GameCube memory card saves kept as a folder of .gci files (Dolphin's "GCI Folder" layout:
// <saves>/memcard/<USA|EUR|JAP>/Card A/<maker>-<gamecode>-<filename>.gci).
//
// The game still talks to a whole 2 MiB card at the EXI level (hw/exi.cpp). At start the
// card image is built from the game's .gci files; after the game writes to the card, the
// card's directory is read back and each save is written out as its own .gci file again.
// A .gci file is the save's 64-byte directory entry followed by its 8 KiB blocks, which is
// what Dolphin imports and exports, so saves move between Dolphin and RecompArch by copying
// files.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace gci
{
constexpr uint32_t kBlockSize = 0x2000;   // one card block (8 KiB)
constexpr uint32_t kEntrySize = 0x40;     // one directory entry
constexpr int kMaxEntries = 127;          // entries in a directory block
constexpr uint32_t kFirstDataBlock = 5;   // header, 2 directories, 2 allocation tables
constexpr uint32_t kMaxCardBlocks = 2048;  // the biggest card: 128 Mbit (2043 blocks for saves)

// The card's checksum of an area: the sum of its big-endian 16-bit words and the sum of
// their inverses, each stored as 0 instead of 0xFFFF. out receives 4 bytes.
void Checksum(const uint8_t* area, size_t size, uint8_t* out);

// Writes both copies of an empty directory (127 free entries) and of an empty block
// allocation table (every data block free) into blocks 1-4 of a card image, as the memory
// card library's CARDFormat does. The header (block 0) is the caller's.
void FormatTables(uint8_t* card, size_t size);

// A whole empty, formatted card of size bytes (sizeMbit: its size in megabits, 16 for 251 blocks,
// 128 for Dolphin's default 2043): erased (0xFF), the header with the serial worked out from
// flashId (12 bytes; the slot's flash ID) and format time 0, then FormatTables. As the memory
// card library's CARDFormat makes one (Dolphin's GCMemcard::Format).
void FormatCard(uint8_t* card, size_t size, uint16_t sizeMbit, const uint8_t* flashId);

// One save: its directory entry (as on the card) and its data, block after block.
struct File
{
    std::array<uint8_t, kEntrySize> entry{};
    std::vector<uint8_t> data;   // blockCount * kBlockSize bytes

    std::string GameCode() const;   // 4 characters, e.g. "G8ME"
    uint16_t BlockCount() const { return (uint16_t)((entry[0x38] << 8) | entry[0x39]); }
    // what makes a save itself: game code + maker code + file name (renaming makes a new one)
    std::string Key() const;
    // the file name Dolphin gives the save when it exports it
    std::string DolphinName() const;
    // the .gci file's bytes: entry, then data
    std::vector<uint8_t> Bytes() const;
};

// Parses a .gci file's bytes. Fails (returns false, with why) when its size does not match
// the block count in its entry.
bool ParseGci(const std::vector<uint8_t>& bytes, File& out, std::string& why);
// Parses one save in any of the formats Dolphin imports (GCMemcardUtils ReadSavefile), told
// apart, as Dolphin does, by the size of their header (the file's size modulo a block): .gci
// (0x40, the directory entry alone), .gcs (GameShark / Action Replay: "GCSAVE", 0x150 bytes,
// the entry at 0x110, the block count taken from the file's size) and .sav (MaxDrive:
// "DATELGC_SAVE", 0xC0 bytes, the entry at 0x80 with some of its bytes swapped).
bool ParseSaveFile(const std::vector<uint8_t>& bytes, File& out, std::string& why);

// Reads every save on a card image from its current directory and block allocation table
// (the copy of each with the higher update counter and a good checksum). Returns false when
// neither copy of the directory or table is valid (an unformatted card, or one being
// formatted right now), or for a size no card has. A save whose block chain is broken (it leaves
// the card, or reaches a block another save has) is left out and named in notes, and its key put
// in broken when given.
bool ReadCard(const uint8_t* card, size_t size, std::vector<File>& out, std::vector<std::string>& notes,
              std::set<std::string>* broken = nullptr);

// Puts saves on a freshly formatted card image (Format in exi.cpp), each in consecutive
// blocks, in both copies of the directory and allocation table. Saves that do not fit
// (127 entries, 251 blocks on a 16 Mbit card) are left out and named in notes, and their keys put
// in leftOut when given (a game's card: its Folder's, so that Sync keeps their files).
void WriteCard(uint8_t* card, size_t size, const std::vector<File>& files, std::vector<std::string>& notes,
               std::set<std::string>* leftOut = nullptr);

// The folder of one game's saves.
struct Folder
{
    std::filesystem::path dir;   // .../Card A
    std::string gameCode;        // first 4 characters of the game ID; only its saves are loaded

    // Reads the game's .gci files (others in the folder are left alone). Remembers which
    // file each save came from, so a later Sync writes it back to the same file.
    std::vector<File> Load(std::vector<std::string>& notes);

    // Writes the saves on the card out to the folder: new or changed saves are written
    // (to a temporary file first, then renamed over the old one, so a crash mid-write never
    // leaves half a save), and the files of saves the game deleted are removed. Does nothing
    // when the card's directory is not valid at the moment.
    // A file no save on the card came from is never written over. When the game makes a save of
    // the same name as one in leftOut (it can't see that one), the old file is renamed to
    // <name>.gci.left-out first: it stays in the folder, and Load doesn't read it.
    void Sync(const uint8_t* card, size_t size, std::vector<std::string>& notes);

    // Writes a save that is in leftOut and has no file here yet (it came from an old card file)
    // as a .gci file, so that it is loaded once the card has room for it.
    void Keep(const File& save, std::vector<std::string>& notes);

    // Called right before Sync changes a file in the folder (writes or removes one): the
    // game's memory card backs the folder up there (save_backup.h)
    std::function<void()> beforeChange;

    std::set<std::string> leftOut;                           // saves here that didn't fit on the card
    std::map<std::string, std::filesystem::path> paths;      // save key -> its file
    std::map<std::string, std::vector<uint8_t>> contents;    // save key -> bytes last written/read
    std::multimap<std::string, std::filesystem::path> ignored;   // further files here with a key Load had already
    std::vector<std::filesystem::path> unreadable;           // .gci files Load couldn't read (each has its note)
    std::vector<std::filesystem::path> setAside;             // files Sync renamed to .left-out, under their new names
    // saves the last Sync (cleared at its start) or a Keep could not write (full disk, locked
    // folder): their old files are untouched, the card still holds the new state, and the next
    // Sync tries again. The memory card tells the player (exi.cpp).
    std::vector<std::filesystem::path> notWritten;
    // saves Keep could not write (key -> the save): the card doesn't hold them, so only this list
    // does. Every Sync tries them again and puts them back in notWritten while they still fail.
    std::map<std::string, File> notKept;
    // saves an earlier session couldn't put in their place because another program had them open: what
    // Load made of them (platform/save_file.h). The memory card tells the player. recovered: the files whose
    // newer save is on the card now; notUsed: newer saves under their new names, because the file was changed since
    std::vector<std::filesystem::path> recovered, notUsed;

private:
    std::map<std::string, std::filesystem::path> failed;   // save key -> the file Sync couldn't write it to
    // Renames a file so that Load doesn't read it (see Sync). False: it couldn't, and is as it was.
    bool SetAside(const std::filesystem::path& file, std::vector<std::string>& notes);
    // The file for a save that has none yet. Never one that exists: a file there is set aside, or,
    // when it is another save's or can't be renamed, the new save gets another name.
    std::filesystem::path NewPath(const File& save, std::vector<std::string>& notes);
};

// The Dolphin region folder for a game ID: "JAP" for ...J.., "USA" for ...E.., else "EUR".
std::string RegionFolder(const std::string& gameId);
}   // namespace gci
