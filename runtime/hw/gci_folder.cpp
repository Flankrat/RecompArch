// Copyright 2008 Dolphin Emulator Project (GCMemcard.cpp)
// Copyright 2014 Dolphin Emulator Project (GCMemcardDirectory.cpp)
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Modified for RecompArch (used here under GPL-2.0-or-later; see CREDITS.md): the card format
// follows Dolphin's Source/Core/Core/HW/GCMemcard/GCMemcard.cpp and its GCI folder,
// GCMemcardDirectory.cpp, adapted to RecompArch's EXI memory card.
//
// GameCube memory card saves as a folder of .gci files (see gci_folder.h). The card format
// (directory, block allocation table, checksums) follows Dolphin's GCMemcard and its GCI
// folder (GPL-2.0-or-later).
#include "gci_folder.h"
#include "../platform/save_file.h"
#include "../platform/utf8_path.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>

namespace fs = std::filesystem;

namespace gci
{
namespace
{
uint16_t BE16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }
void PutBE16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

// Directory block layout: 127 entries, then the update counter at 0x1FFA and the checksum
// of everything before it at 0x1FFC.
bool DirValid(const uint8_t* dir)
{
    uint8_t sum[4];
    Checksum(dir, 0x1FFC, sum);
    return memcmp(sum, dir + 0x1FFC, 4) == 0;
}
// Allocation table layout: checksum of the rest at 0, update counter at 4, free blocks at 6,
// last allocated block at 8, then one 16-bit entry per data block from 0x0A: the next block
// of the same save, 0xFFFF for a save's last block, 0 for a free block.
bool BatValid(const uint8_t* bat)
{
    uint8_t sum[4];
    Checksum(bat + 4, kBlockSize - 4, sum);
    return memcmp(sum, bat, 4) == 0;
}

// the valid copy with the higher update counter (counters compare as signed, so they may wrap)
const uint8_t* Newest(const uint8_t* a, bool aValid, const uint8_t* b, bool bValid, size_t counterAt)
{
    if (!aValid) return bValid ? b : nullptr;
    if (!bValid) return a;
    return (int16_t)BE16(b + counterAt) > (int16_t)BE16(a + counterAt) ? b : a;
}

// Two .gci files hold the same save. The first-block field (entry 0x36) only says where the
// save sat on the card it was exported from, so a save from Dolphin that the game has not
// touched is not rewritten just because our card put it somewhere else.
bool SameSave(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
{
    if (a.size() != b.size() || a.size() < kEntrySize) return false;
    return memcmp(a.data(), b.data(), 0x36) == 0 && memcmp(a.data() + 0x38, b.data() + 0x38, a.size() - 0x38) == 0;
}

// writes a whole file safely: to a new file beside it, closed and checked, then renamed over the old one
// (platform/save_file.h; on failure the old file stays and why goes to error. When another program has
// the old file open for too long, the new one stays beside it and Load puts it in its place)
bool WriteAll(const fs::path& p, const std::vector<uint8_t>& bytes, std::string& error)
{
    return SaveFile_Replace(p, bytes, &error, { .keep = true });
}
}   // namespace

void Checksum(const uint8_t* area, size_t size, uint8_t* out)
{
    uint16_t sum = 0, inv = 0;
    for (size_t i = 0; i < size; i += 2)
    {
        uint16_t d = BE16(area + i);
        sum += d;
        inv += (uint16_t)(d ^ 0xFFFF);
    }
    if (sum == 0xFFFF) sum = 0;
    if (inv == 0xFFFF) inv = 0;
    PutBE16(out, sum);
    PutBE16(out + 2, inv);
}

void FormatTables(uint8_t* card, size_t size)
{
    const uint32_t blocks = (uint32_t)(size / kBlockSize);
    for (int copy = 0; copy < 2; copy++)
    {
        uint8_t* dir = card + kBlockSize * (1 + copy);
        memset(dir, 0xFF, kBlockSize);             // every entry free (game code FFFFFFFF)
        PutBE16(dir + 0x1FFA, 0);                  // update counter
        Checksum(dir, 0x1FFC, dir + 0x1FFC);
        uint8_t* bat = card + kBlockSize * (3 + copy);
        memset(bat, 0, kBlockSize);                // every block free
        PutBE16(bat + 6, (uint16_t)(blocks - kFirstDataBlock));   // free blocks
        PutBE16(bat + 8, kFirstDataBlock - 1);     // last allocated block
        Checksum(bat + 4, kBlockSize - 4, bat);
    }
}

void FormatCard(uint8_t* card, size_t size, uint16_t sizeMbit, const uint8_t* flashId)
{
    memset(card, 0xFF, size);
    uint8_t* h = card;
    uint64_t rand = 0;   // format time 0
    for (int i = 0; i < 12; i++)
    {
        rand = ((rand * 0x41C64E6Dull) + 0x3039ull) >> 16;
        h[i] = (uint8_t)(flashId[i] + (uint32_t)rand);
        rand = ((rand * 0x41C64E6Dull) + 0x3039ull) >> 16;
        rand &= 0x7FFF;
    }
    memset(h + 0x0C, 0, 0x1A);   // format time, SRAM bias, language, ...
    PutBE16(h + 0x22, sizeMbit);  // size in Mbit; encoding 0 (ANSI)
    Checksum(h, 0x1FC, h + 0x1FC);
    FormatTables(card, size);    // empty directories and allocation tables
}

std::string File::GameCode() const { return std::string((const char*)entry.data(), 4); }

std::string File::Key() const
{
    // game code (0-3), maker code (4-5), file name (0x08, 32 bytes, NUL-padded)
    std::string name((const char*)entry.data() + 8, 32);
    name.resize(strnlen(name.c_str(), 32));
    return std::string((const char*)entry.data(), 6) + "/" + name;
}

std::string File::DolphinName() const
{
    // Dolphin: "<maker>-<gamecode>-<filename>.gci", with characters that can't be in a file
    // name written as __xx__ (their hex value)
    std::string raw = std::string((const char*)entry.data() + 4, 2) + "-" + GameCode() + "-";
    std::string name((const char*)entry.data() + 8, 32);
    raw += name.substr(0, strnlen(name.c_str(), 32));
    std::string out;
    for (unsigned char c : raw)
    {
        if (c < 0x20 || c >= 0x7F || strchr("\"*/:<>?\\|", c))
        {
            char hex[8];
            snprintf(hex, sizeof hex, "__%02x__", c);
            out += hex;
        }
        else
            out += (char)c;
    }
    return out + ".gci";
}

std::vector<uint8_t> File::Bytes() const
{
    std::vector<uint8_t> b(entry.begin(), entry.end());
    b.insert(b.end(), data.begin(), data.end());
    return b;
}

bool ParseGci(const std::vector<uint8_t>& bytes, File& out, std::string& why)
{
    if (bytes.size() < kEntrySize) { why = "shorter than a directory entry"; return false; }
    memcpy(out.entry.data(), bytes.data(), kEntrySize);
    size_t want = kEntrySize + (size_t)out.BlockCount() * kBlockSize;
    if (out.BlockCount() == 0 || bytes.size() != want)
    {
        why = "size " + std::to_string(bytes.size()) + " does not match its " + std::to_string(out.BlockCount()) +
              " blocks (not a .gci file; a .gcs or .sav goes in with Game > Import save)";
        return false;
    }
    out.data.assign(bytes.begin() + kEntrySize, bytes.end());
    return true;
}

bool ParseSaveFile(const std::vector<uint8_t>& bytes, File& out, std::string& why)
{
    constexpr size_t kGcsHeader = 0x150, kGcsEntryAt = 0x110, kSavHeader = 0xC0, kSavEntryAt = 0x80;
    const size_t header = bytes.size() % kBlockSize;
    auto blocksAfter = [&](size_t at) {
        out.data.assign(bytes.begin() + at, bytes.end());
        return true;
    };
    if (header == kEntrySize) return ParseGci(bytes, out, why);
    if (header == kGcsHeader)
    {
        if (memcmp(bytes.data(), "GCSAVE", 6) != 0) { why = "not a .gcs file (no GCSAVE)"; return false; }
        memcpy(out.entry.data(), bytes.data() + kGcsEntryAt, kEntrySize);
        // (the block count in a .gcs entry is often 1 whatever the save's size: GameShark's
        // own software kept it in the .gsv file; Dolphin works it out from the size)
        size_t blocks = (bytes.size() - kGcsHeader) / kBlockSize;
        if (blocks == 0) { why = "a .gcs file with no blocks"; return false; }
        if (blocks > kMaxCardBlocks) { why = "a .gcs file bigger than a memory card"; return false; }
        PutBE16(out.entry.data() + 0x38, (uint16_t)blocks);
        return blocksAfter(kGcsHeader);
    }
    if (header == kSavHeader)
    {
        if (memcmp(bytes.data(), "DATELGC_SAVE", 12) != 0) { why = "not a .sav file (no DATELGC_SAVE)"; return false; }
        memcpy(out.entry.data(), bytes.data() + kSavEntryAt, kEntrySize);
        // MaxDrive stores these 16-bit fields with their bytes swapped (Dolphin's ByteswapDEntrySavHeader)
        for (size_t p : { 0x06, 0x2C, 0x2E, 0x30, 0x32, 0x34, 0x36, 0x38, 0x3A, 0x3C, 0x3E })
            std::swap(out.entry[p], out.entry[p + 1]);
        if (bytes.size() != kSavHeader + (size_t)out.BlockCount() * kBlockSize || out.BlockCount() == 0)
        {
            why = "a .sav file whose size does not match its block count";
            return false;
        }
        return blocksAfter(kSavHeader);
    }
    why = "not a GameCube save (.gci, .gcs or .sav)";
    return false;
}

bool ReadCard(const uint8_t* card, size_t size, std::vector<File>& out, std::vector<std::string>& notes,
              std::set<std::string>* broken)
{
    out.clear();
    // (a bigger file isn't a card; the allocation table's block has no entries for more either)
    if (size < (size_t)kBlockSize * kFirstDataBlock || size > (size_t)kBlockSize * kMaxCardBlocks) return false;
    const uint32_t blocks = (uint32_t)(size / kBlockSize);
    const uint8_t* d0 = card + kBlockSize * 1;
    const uint8_t* d1 = card + kBlockSize * 2;
    const uint8_t* b0 = card + kBlockSize * 3;
    const uint8_t* b1 = card + kBlockSize * 4;
    const uint8_t* dir = Newest(d0, DirValid(d0), d1, DirValid(d1), 0x1FFA);
    const uint8_t* bat = Newest(b0, BatValid(b0), b1, BatValid(b1), 4);
    if (!dir || !bat) return false;

    // each block belongs to one save: a second save (or the same one again) that reaches a block
    // already read has a broken chain. Without this a damaged card could hold 127 saves as big as
    // the whole card, 2 GB in memory from a 16 MB file.
    std::vector<bool> taken(blocks);
    for (int i = 0; i < kMaxEntries; i++)
    {
        const uint8_t* e = dir + i * kEntrySize;
        if (BE16(e) == 0xFFFF && BE16(e + 2) == 0xFFFF) continue;   // empty entry: game code FFFFFFFF
        File f;
        memcpy(f.entry.data(), e, kEntrySize);
        uint16_t count = f.BlockCount();
        uint16_t block = BE16(e + 0x36);
        std::vector<uint16_t> chain;
        bool ok = count > 0 && count <= blocks;   // (a save can't have more blocks than the card)
        for (uint16_t n = 0; ok && n < count; n++)
        {
            if (block < kFirstDataBlock || block >= blocks || taken[block]) { ok = false; break; }
            taken[block] = true;
            chain.push_back(block);
            const uint8_t* src = card + (size_t)block * kBlockSize;
            f.data.insert(f.data.end(), src, src + kBlockSize);
            block = BE16(bat + 0x0A + 2 * (block - kFirstDataBlock));   // next block of this save
        }
        if (!ok)
        {
            for (uint16_t b : chain) taken[b] = false;   // (they may be another save's, whose chain is whole)
            notes.push_back("save \"" + f.Key() + "\" has a broken block chain on the card; not written out");
            if (broken) broken->insert(f.Key());
            continue;
        }
        out.push_back(std::move(f));
    }
    return true;
}

void WriteCard(uint8_t* card, size_t size, const std::vector<File>& files, std::vector<std::string>& notes,
               std::set<std::string>* leftOut)
{
    const uint32_t blocks = (uint32_t)(size / kBlockSize);
    uint8_t* dir = card + kBlockSize * 1;
    uint8_t* bat = card + kBlockSize * 3;
    int index = 0;
    uint32_t next = kFirstDataBlock;
    for (const File& f : files)
    {
        uint16_t count = f.BlockCount();
        if (index >= kMaxEntries || next + count > blocks)
        {
            notes.push_back("save \"" + f.Key() + "\" (" + std::to_string(count) +
                            " blocks) does not fit on the card with the others; left in the folder untouched");
            if (leftOut) leftOut->insert(f.Key());
            continue;
        }
        uint8_t* e = dir + index++ * kEntrySize;
        memcpy(e, f.entry.data(), kEntrySize);
        PutBE16(e + 0x36, (uint16_t)next);   // first block
        memcpy(card + (size_t)next * kBlockSize, f.data.data(), (size_t)count * kBlockSize);
        for (uint16_t n = 0; n < count; n++)   // chain: each block points to the next, the last to FFFF
        {
            uint32_t b = next + n;
            PutBE16(bat + 0x0A + 2 * (b - kFirstDataBlock), n + 1 < count ? (uint16_t)(b + 1) : 0xFFFF);
        }
        next += count;
    }
    PutBE16(bat + 6, (uint16_t)(blocks - next));    // free blocks
    PutBE16(bat + 8, (uint16_t)(next - 1));         // last allocated block (4 when the card is empty)
    Checksum(dir, 0x1FFC, dir + 0x1FFC);
    Checksum(bat + 4, kBlockSize - 4, bat);
    // the backup copies are the same
    memcpy(card + kBlockSize * 2, dir, kBlockSize);
    memcpy(card + kBlockSize * 4, bat, kBlockSize);
}

std::vector<File> Folder::Load(std::vector<std::string>& notes)
{
    std::vector<File> files;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return files;
    // (what versions before platform/save_file.h left when they were ended in the middle of a write)
    std::vector<fs::path> old;
    for (const auto& it : fs::directory_iterator(dir, ec))
        if (it.path().extension() == ".tmp" && it.path().stem().extension() == ".gci" && it.is_regular_file(ec)) old.push_back(it.path());
    for (const fs::path& p : old)
        if (std::error_code e; fs::last_write_time(p, e) < fs::file_time_type::clock::now() - std::chrono::minutes(10) && !e) fs::remove(p, e);
    std::map<fs::path, fs::path> newer;   // a save another program still has open -> its newer state
    for (const SaveFileFound& s : SaveFile_RecoverFolder(dir))
    {
        if (s.state == SaveFileFound::NotUsed) notUsed.push_back(s.file);
        else recovered.push_back(s.save);
        if (s.state == SaveFileFound::Waiting) newer[s.save] = s.file;
        notes.push_back(PathToUtf8(s.save.filename()) + (s.state == SaveFileFound::Restored  ? ": the save that couldn't be put here last time is in its place now"
                                                         : s.state == SaveFileFound::Waiting ? ": another program still has it open; its newer state is read from " + PathToUtf8(s.file.filename())
                                                                                             : ": was changed since; the save that couldn't be put here is " + PathToUtf8(s.file.filename())));
    }
    std::vector<fs::path> list;
    for (const auto& it : fs::directory_iterator(dir, ec))
    {
        std::string ext = PathToUtf8(it.path().extension());
        for (char& c : ext) c = (char)tolower((unsigned char)c);
        if (it.is_regular_file(ec) && ext == ".gci") list.push_back(it.path());
    }
    std::sort(list.begin(), list.end());   // same card layout every time
    for (const fs::path& p : list)
    {
        std::vector<uint8_t> bytes, now;
        File f;
        std::string why;
        // (contents stays what the file holds, so the next Sync writes the newer state)
        const auto kept = newer.find(p);
        const bool read = SaveFile_Read(p, bytes);
        if (kept == newer.end() ? !read : !SaveFile_Read(kept->second, now))
        {
            notes.push_back(PathToUtf8(p.filename()) + ": couldn't be read (does another program have it open?)");
            unreadable.push_back(p);
            continue;
        }
        if (!ParseGci(kept == newer.end() ? bytes : now, f, why))
        {
            notes.push_back(PathToUtf8(p.filename()) + ": " + why);
            continue;
        }
        if (f.GameCode() != gameCode) continue;   // another game's save
        if (paths.count(f.Key()))
        {
            notes.push_back(PathToUtf8(p.filename()) + ": same save as " + PathToUtf8(paths[f.Key()].filename()) +
                            "; ignored");
            ignored.emplace(f.Key(), p);
            continue;
        }
        paths[f.Key()] = p;
        contents[f.Key()] = std::move(bytes);
        files.push_back(std::move(f));
    }
    return files;
}

bool Folder::SetAside(const fs::path& file, std::vector<std::string>& notes)
{
    std::error_code ec;
    fs::path to = file;
    to += ".left-out";
    for (int i = 2; fs::exists(to, ec); i++)
    {
        to = file;
        to += ".left-out" + std::to_string(i);
    }
    fs::rename(file, to, ec);
    if (ec)
    {
        notes.push_back("could not rename " + PathToUtf8(file.filename()) + " (" + ec.message() + "); left as it is");
        return false;
    }
    notes.push_back("kept the older " + PathToUtf8(file.filename()) + " as " + PathToUtf8(to.filename()));
    setAside.push_back(to);
    return true;
}

fs::path Folder::NewPath(const File& save, std::vector<std::string>& notes)
{
    std::error_code ec;
    const fs::path path = dir / save.DolphinName();
    if (!fs::exists(path, ec)) return path;
    // is it another save's? (Windows: two names that differ only in upper and lower case are one file)
    bool inUse = false;
    for (const auto& [key, other] : paths) inUse = inUse || fs::equivalent(path, other, ec);
    if (!inUse && SetAside(path, notes)) return path;
    fs::path other;
    int i = 2;
    do
    {
        other = path;
        other.replace_filename(path.stem());
        other += " (" + std::to_string(i++) + ").gci";
    } while (fs::exists(other, ec));
    return other;
}

void Folder::Keep(const File& save, std::vector<std::string>& notes)
{
    const std::string key = save.Key();
    if (paths.count(key)) return;
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (beforeChange) beforeChange();
    fs::path path = NewPath(save, notes);
    std::vector<uint8_t> bytes = save.Bytes();
    std::string why;
    if (!WriteAll(path, bytes, why))
    {
        notes.push_back("could not write " + PathToUtf8(path) + ": " + why);
        notWritten.push_back(path);
        notKept[key] = save;   // (the next Sync tries again: the card doesn't hold this save)
        return;
    }
    notKept.erase(key);
    notes.push_back("saved " + PathToUtf8(path.filename()));
    paths[key] = path;
    contents[key] = std::move(bytes);
}

void Folder::Sync(const uint8_t* card, size_t size, std::vector<std::string>& notes)
{
    const SaveWriting writing;   // (all files of the card, not only each: platform/save_gate.h)
    std::vector<File> files;
    // (a save the card still lists but can't be read whole isn't a deleted one: its file stays as
    // it is. It used to be removed, right after the note that the save was "not written out")
    std::set<std::string> present;
    if (!ReadCard(card, size, files, notes, &present)) return;   // (notWritten stays: nothing was tried)
    notWritten.clear();
    std::error_code ec;
    fs::create_directories(dir, ec);

    for (const File& f : files)
    {
        std::string key = f.Key();
        present.insert(key);
        std::vector<uint8_t> bytes = f.Bytes();
        auto old = contents.find(key);
        const bool same = old != contents.end() && SameSave(old->second, bytes);
        // The game made a save with the name of one that didn't fit on the card. It never saw that
        // one, so this isn't a newer state of it: the old file is kept under another name and the
        // new save gets a file of its own. From here on the name is an ordinary save's again, whose
        // file goes when the game deletes it.
        const bool wasLeftOut = leftOut.erase(key) > 0;
        if (same) continue;   // unchanged
        if (beforeChange) beforeChange();
        auto p = paths.find(key);
        if (wasLeftOut && p != paths.end())
        {
            SetAside(p->second, notes);   // (if it can't be renamed, NewPath finds another name)
            paths.erase(p);
            contents.erase(key);
            p = paths.end();
        }
        if (p == paths.end())
        {
            // a new save: other files that say they are this one would hide it at the next start
            auto [from, to] = ignored.equal_range(key);
            for (auto i = from; i != to; ++i) SetAside(i->second, notes);
            ignored.erase(from, to);
        }
        fs::path path = p != paths.end() ? p->second : NewPath(f, notes);
        // (on failure the old file stays whole, and contents keeps the old bytes: the next Sync
        // sees the save as changed and tries again)
        std::string why;
        if (!WriteAll(path, bytes, why))
        {
            notes.push_back("could not write " + PathToUtf8(path) + ": " + why);
            notWritten.push_back(path);
            failed[key] = path;
            continue;
        }
        failed.erase(key);
        notes.push_back("saved " + PathToUtf8(path.filename()));
        paths[key] = path;
        contents[key] = std::move(bytes);
    }
    // a save that didn't fit on the card (WriteCard) was never the game's to delete: its file stays.
    // (It used to be removed at the first write, though the note said "left in the folder untouched")
    for (const std::string& key : leftOut) present.insert(key);
    // a save that couldn't be written and that the game has deleted since doesn't come back at the next start
    std::erase_if(failed, [&](const auto& f) {
        if (present.count(f.first)) return false;
        SaveFile_Forget(f.second);
        return true;
    });
    // saves the game deleted (or renamed): remove their files, as Dolphin does
    for (auto it = paths.begin(); it != paths.end();)
    {
        if (present.count(it->first)) { ++it; continue; }
        if (beforeChange) beforeChange();
        SaveFile_Forget(it->second);
        fs::remove(it->second, ec);
        // (further files that say they are this save would bring it back at the next start)
        auto [from, to] = ignored.equal_range(it->first);
        for (auto i = from; i != to; ++i) SetAside(i->second, notes);
        ignored.erase(from, to);
        notes.push_back("removed " + PathToUtf8(it->second.filename()) + " (the game deleted that save)");
        contents.erase(it->first);
        it = paths.erase(it);
    }
    // saves from an old card file that had no room on the card and that Keep couldn't write: tried
    // again here. (Sync cleared notWritten above; without this they dropped off the list, and the
    // player was told "Saves written" while one of them was still only in the card file)
    std::map<std::string, File> retry;
    retry.swap(notKept);
    for (const auto& [key, save] : retry)
    {
        if (leftOut.count(key))
        {
            Keep(save, notes);   // (on failure it is back in notKept and notWritten)
            continue;
        }
        // The game has made a save of that name since (it never saw this one): the older one is
        // written as <name>.gci.left-out, as Sync sets aside a left-out save's file in that case.
        // Load doesn't read it (the game's own save of that name is the one on the card), and the
        // player is told where it is (setAside).
        if (beforeChange) beforeChange();
        fs::path path = dir / save.DolphinName();
        path += ".left-out";
        for (int i = 2; fs::exists(path, ec); i++)
        {
            path = dir / save.DolphinName();
            path += ".left-out" + std::to_string(i);
        }
        std::string why;
        if (!WriteAll(path, save.Bytes(), why))
        {
            notes.push_back("could not write " + PathToUtf8(path) + ": " + why);
            notWritten.push_back(path);
            notKept.emplace(key, save);
            continue;
        }
        notes.push_back("kept the older save from the card file as " + PathToUtf8(path.filename()) +
                        " (the game has made a save of that name since)");
        setAside.push_back(path);
    }
}

std::string RegionFolder(const std::string& gameId)
{
    char r = gameId.size() > 3 ? gameId[3] : 'E';
    if (r == 'J') return "JAP";
    if (r == 'E') return "USA";
    return "EUR";
}
}   // namespace gci
