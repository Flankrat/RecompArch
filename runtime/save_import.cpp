// SPDX-License-Identifier: GPL-3.0-or-later
// Save import (save_import.h), following Dolphin's GCMemcardManager import (GCMemcardUtils
// ReadSavefile for the file formats; a save of the same game, maker and file name replaces the
// one there) and its Wii save import, which copies a title's data folder into the NAND.
#include "save_import.h"
#include "hw/gci_folder.h"
#include "log.h"
#include "platform/platform.h"
#include "platform/save_file.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>

namespace fs = std::filesystem;

namespace
{
std::string U8(const fs::path& p)
{
    std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

std::string Lower(std::string s)
{
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

std::vector<uint8_t> ReadFile(const fs::path& p)
{
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return {};   // (a folder opens as a file on Linux, and reading it throws)
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
}

// written to a temporary file, closed and checked, then renamed over the target (a crash or a
// full disk never leaves half a save; platform/save_file.h). why: the failed step.
bool WriteFile(const fs::path& p, const std::vector<uint8_t>& bytes, std::string& why)
{
    return SaveFile_Replace(p, bytes, &why);
}

// A name next to p that isn't taken: "<p>.before-import", then "<p>.before-import-2", ...
fs::path KeepName(const fs::path& p)
{
    std::error_code ec;
    for (int n = 1;; n++)
    {
        fs::path k = p;
        k += n == 1 ? ".before-import" : std::format(".before-import-{}", n);
        if (!fs::exists(k, ec)) return k;
    }
}

// the 8 hex digits of a Wii title's second half: the game ID's first 4 characters ("RSBE" -> 52534245)
std::string TitleHex(const std::string& gameId)
{
    std::string h;
    for (size_t i = 0; i < 4 && i < gameId.size(); i++) h += std::format("{:02x}", (unsigned char)gameId[i]);
    return h;
}

bool IsCardImageExt(const std::string& ext) { return ext == ".raw" || ext == ".gcp" || ext == ".mci"; }

// the folder of a Wii game's save in a NAND
fs::path WiiSaveIn(const fs::path& nand, const std::string& titles, const std::string& gameId)
{
    return nand / "title" / titles / TitleHex(gameId) / "data";
}

// A game's save data folder (title/00010000/<hex>/data, or in 00010004), wherever in Dolphin's layout the
// player pointed; empty when there's none. A data folder counts only inside this game's <hex>
// folder: another game's is never taken. With several, the one of titles comes first (where this disc keeps its save), and one with
// files in it before an empty one.
fs::path WiiDataFolder(const fs::path& source, const std::string& hex, const std::string& titles)
{
    const char* other = titles == kWiiDiscTitles ? kWiiChannelDiscTitles : kWiiDiscTitles;
    const fs::path candidates[] = {
        source,                                                  // .../<hex>/data itself
        source / "data",                                         // .../<hex>
        source / hex / "data",                                   // .../title/00010000
        // Dolphin's Wii folder (its NAND), and its user folder
        source / "title" / titles / hex / "data",
        source / "Wii" / "title" / titles / hex / "data",
        source / "title" / other / hex / "data",
        source / "Wii" / "title" / other / hex / "data",
    };
    std::error_code ec;
    fs::path empty;
    for (const fs::path& c : candidates)
        if (Lower(U8(c.filename())) == "data" && Lower(U8(c.parent_path().filename())) == hex && fs::is_directory(c, ec))
        {
            if (!fs::is_empty(c, ec)) return c;
            if (empty.empty()) empty = c;
        }
    return empty;
}

// The first 4 characters of a game ID as every real one is: letters and digits. The code in
// a save is whatever its file holds, and saves of games that aren't installed wait in a folder of
// that name (SaveImport_All): any other code isn't a game's, and its save is left out.
bool PlainGameCode(const std::string& code)
{
    return code.size() == 4 && std::all_of(code.begin(), code.end(), [](char c) {
               return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
           });
}

// The Wii games (first 4 characters of their game IDs) a folder has saves of, as WiiDataFolder
// finds them: the <hex> folders with a data folder, in any of those places
std::vector<std::string> WiiSaveCodes(const fs::path& source)
{
    std::vector<std::string> codes;
    std::error_code ec;
    auto addHex = [&](const fs::path& hexDir) {
        std::string h = Lower(U8(hexDir.filename()));
        if (h.size() != 8 || !fs::is_directory(hexDir / "data", ec)) return;
        std::string code;
        for (size_t i = 0; i < 8; i += 2) code += (char)strtol(h.substr(i, 2).c_str(), nullptr, 16);
        if (PlainGameCode(code) && std::find(codes.begin(), codes.end(), code) == codes.end()) codes.push_back(code);
    };
    if (Lower(U8(source.filename())) == "data") addHex(source.parent_path());
    addHex(source);
    for (const fs::path& titles : { source, source / "title" / kWiiDiscTitles, source / "title" / kWiiChannelDiscTitles,
                                    source / "Wii" / "title" / kWiiDiscTitles, source / "Wii" / "title" / kWiiChannelDiscTitles })
        if (fs::is_directory(titles, ec))
            for (const auto& e : fs::directory_iterator(titles, ec))
                if (e.is_directory(ec)) addHex(e.path());
    return codes;
}

// The saves of a memory card image, false when it isn't one (an unformatted or unknown file)
bool CardSaves(const std::vector<uint8_t>& bytes, std::vector<gci::File>& out, std::vector<std::string>& notes)
{
    // (a card has at least its 5 system blocks, in whole blocks: 4 Mbit 59-block cards and up)
    if (bytes.size() < gci::kBlockSize * gci::kFirstDataBlock || bytes.size() % gci::kBlockSize) return false;
    return gci::ReadCard(bytes.data(), bytes.size(), out, notes);
}

// One save into the game's card folder: replaces the save of the same game, maker and file
// name (its old file kept as .before-import), or is added as Dolphin names it
// since: the save has waited since then (SaveImport_TakeWaiting) and gives way to one that was written later
void PutSave(const gci::File& save, gci::Folder& folder, SaveImportResult& r, const fs::file_time_type* since = nullptr)
{
    std::error_code ec;
    fs::create_directories(folder.dir, ec);
    std::vector<uint8_t> bytes = save.Bytes();
    auto it = folder.paths.find(save.Key());
    fs::path path = it != folder.paths.end() ? it->second : folder.dir / save.DolphinName();
    auto old = folder.contents.find(save.Key());
    if (old != folder.contents.end() && old->second == bytes)
    {
        r.lines.push_back(std::format("{}: already here, the same", U8(path.filename())));
        return;
    }
    if (std::error_code none; since && fs::exists(path, none))
        if (const auto here = fs::last_write_time(path, none); !none && here >= *since)
        {
            r.lines.push_back(std::format("{}: the save here is newer than the one that waited; it stays", U8(path.filename())));
            return;
        }
    fs::path keep;   // where the save that was here went (empty: there was none)
    if (fs::exists(path, ec))
    {
        // A copy, not a rename: until the new one is whole under its name, the old one stays there. (Renamed
        // away first, there was no save under the name if the program was ended just then.)
        std::vector<uint8_t> before;
        std::string whyNot = "it can't be read";
        keep = KeepName(path);
        if (!SaveFile_Read(path, before) || !WriteFile(keep, before, whyNot))
        {
            r.lines.push_back(std::format("{}: the old save couldn't be kept aside ({}); not replaced", U8(path.filename()), whyNot));
            r.failed++;
            return;
        }
        std::error_code time;
        if (const auto t = fs::last_write_time(path, time); !time) fs::last_write_time(keep, t, time);
    }
    std::string why;
    if (!WriteFile(path, bytes, why))
    {
        r.lines.push_back(std::format("{}: couldn't be written ({})", U8(path), why));
        if (!keep.empty()) fs::remove(keep, ec);   // (the save that was here is still under its name)
        r.failed++;
        return;
    }
    if (!keep.empty()) r.lines.push_back(std::format("{}: the save here was kept as {}", U8(path.filename()), U8(keep.filename())));
    folder.paths[save.Key()] = path;
    folder.contents[save.Key()] = std::move(bytes);
    r.imported++;
    r.lines.push_back(std::format("imported {} ({} blocks)", U8(path.filename()), save.BlockCount()));
}
}   // namespace

bool SaveImport_DiscId(const fs::path& install, std::string& gameId, bool& wii)
{
    std::vector<uint8_t> boot = ReadFile(install / "sys" / "boot.bin");
    if (boot.size() < 0x20) return false;
    gameId.assign((const char*)boot.data(), 6);
    // the disc header's magic words: Wii at 0x18, GameCube at 0x1C
    auto be32 = [&](size_t at) { return (uint32_t)boot[at] << 24 | boot[at + 1] << 16 | boot[at + 2] << 8 | boot[at + 3]; };
    wii = be32(0x18) == 0x5D1C9EA3;
    return wii || be32(0x1C) == 0xC2339F3D;
}

// waiting: the source is a waiting save's folder, whose saves give way to newer ones (PutSave)
static SaveImportResult ImportGameCube(const fs::path& source, const std::string& gameId, const fs::path& nandDir, bool waiting)
{
    SaveImportResult r;
    const std::string code = gameId.substr(0, 4);
    gci::Folder folder;
    folder.dir = nandDir / "memcard" / gci::RegionFolder(gameId) / "Card A";
    folder.gameCode = code;
    std::vector<std::string> notes;
    folder.Load(notes);   // (the saves already here, so one of the same name is replaced)

    // what the source holds: saves, by where they came from
    std::vector<std::pair<fs::path, gci::File>> saves;
    int otherGames = 0;
    std::error_code ec;
    auto takeFile = [&](const fs::path& p, bool alone) {
        std::vector<uint8_t> bytes;
        if (!SaveFile_Read(p, bytes))
        {
            r.failed++;
            const std::string line = std::format("{}: couldn't be read (does another program have it open?); not imported", U8(p.filename()));
            if (alone) r.error = line;
            else r.lines.push_back(line);
            return;
        }
        std::string ext = Lower(U8(p.extension()));
        std::vector<gci::File> card;
        if ((IsCardImageExt(ext) || bytes.size() % gci::kBlockSize == 0) && CardSaves(bytes, card, notes))
        {
            for (gci::File& f : card)
                if (f.GameCode() == code) saves.emplace_back(p, std::move(f));
                else otherGames++;
            return;
        }
        gci::File f;
        std::string why;
        if (!gci::ParseSaveFile(bytes, f, why))
        {
            if (alone) r.error = std::format("{}: {}", U8(p.filename()), why);
            return;
        }
        if (f.GameCode() != code)
        {
            otherGames++;
            if (alone)
                r.error = std::format("{} is a save of the game {}, not of this one ({}): it would never be loaded",
                                      U8(p.filename()), f.GameCode(), code);
            return;
        }
        saves.emplace_back(p, std::move(f));
    };
    if (fs::is_directory(source, ec))
    {
        // a folder of saves (Dolphin's GCI folder): its .gci, .gcs and .sav files
        for (const auto& e : fs::directory_iterator(source, ec))
        {
            std::string ext = Lower(U8(e.path().extension()));
            if (!e.is_directory(ec) && (ext == ".gci" || ext == ".gcs" || ext == ".sav")) takeFile(e.path(), false);
        }
    }
    else
        takeFile(source, true);
    if (!r.error.empty()) return r;
    if (saves.empty())
    {
        if (!r.failed)   // (else the lines say which file couldn't be read: there may be a save in it)
            r.error = otherGames ? std::format("{} has saves of other games only, none of this one ({})", U8(source.filename()), code)
                                 : std::format("{} has no GameCube saves", U8(source.filename()));
        return r;
    }
    for (const auto& [from, save] : saves)
    {
        const auto since = waiting ? fs::last_write_time(from, ec) : fs::file_time_type{};
        PutSave(save, folder, r, waiting && !ec ? &since : nullptr);
    }
    if (otherGames) r.lines.push_back(std::format("({} saves of other games were left out)", otherGames));
    for (const std::string& n : notes) r.lines.push_back(n);
    LOG_INFO("save import: {} GameCube saves from {} into {}", r.imported, U8(source), U8(folder.dir));
    return r;
}

SaveImportResult SaveImport_GameCube(const fs::path& source, const std::string& gameId, const fs::path& nandDir)
{
    return ImportGameCube(source, gameId, nandDir, false);
}

// ---- a Wii save is a folder of files that belong together, so it is put in place whole. The new one is written into
// data.importing beside the old one and is called data.import-ready once every file is in it and on the disk. Only then does the
// old one step aside (data.before-import) and the new one take its name. Two folders can't change places in one step, so if the
// program ends between those two, there is no data folder but a ready one: SaveImport_Recover finishes that.
static fs::path Beside(const fs::path& data, const char* ending)
{
    fs::path p = data;
    p += ending;
    return p;
}
static bool HasFiles(const fs::path& dir)
{
    std::error_code ec;
    return fs::is_directory(dir, ec) && !fs::is_empty(dir, ec);
}
// The ready folder gets the save's name. True also when somebody else has just done that (a game that starts meanwhile)
static bool PutReady(const fs::path& ready, const fs::path& target, std::string& why)
{
    std::error_code ec;
    if (!HasFiles(target)) fs::remove(target, ec);   // (an empty folder: Windows renames nothing over one)
    return SaveFile_Rename(ready, target, &why) || (!fs::exists(ready, ec) && HasFiles(target));
}

// A folder of our own beside the save, with a name that is free: <data><ending>, or <data><ending>-2, ... What earlier imports left
// under these names goes first, as far as it can be deleted
static fs::path OwnFolder(const fs::path& data, const char* ending)
{
    const std::string first = U8(Beside(data, ending).filename());
    std::error_code ec;
    std::vector<fs::path> left;
    for (fs::directory_iterator it(data.parent_path(), ec), end; !ec && it != end; it.increment(ec))
        if (const std::string name = U8(it->path().filename()); name == first || name.starts_with(first + "-")) left.push_back(it->path());
    for (const fs::path& p : left) fs::remove_all(p, ec);
    fs::path own = Beside(data, ending);
    for (int n = 2; fs::exists(fs::symlink_status(own, ec)); n++) own = Beside(data, std::format("{}-{}", ending, n).c_str());
    return own;
}
// A ready folder that isn't to become the save. Whatever has that name is taken for a whole save (SaveImport_Recover), and deleting
// goes file by file and stops at one that another program has open: so it loses the name first, in one step, and is deleted under
// another. False: it couldn't be renamed; nothing in it was touched, it is still whole
static bool DropReady(const fs::path& data, std::string& why)
{
    const fs::path ready = Beside(data, ".import-ready");
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(ready, ec))) return true;
    const fs::path dropped = OwnFolder(data, ".import-dropped");
    if (!SaveFile_Rename(ready, dropped, &why)) return false;
    fs::remove_all(dropped, ec);   // (what can't be deleted now goes at the next import)
    return true;
}

void SaveImport_Recover(const std::string& gameId, const fs::path& nandDir, const std::string& titles)
{
    const fs::path target = WiiSaveIn(nandDir, titles, gameId);
    // Older versions kept the save of every disc in 00010000, where a game that installs a channel doesn't look: one that an
    // import left there gets to its place, when there is none yet
    if (titles != kWiiDiscTitles)
        if (const fs::path old = WiiSaveIn(nandDir, kWiiDiscTitles, gameId); HasFiles(old) && !HasFiles(target))
        {
            std::error_code made;
            std::string no;
            fs::create_directories(target.parent_path(), made);
            if (PutReady(old, target, no)) LOG_INFO("save import: the save in {} is in {} now, where the game looks for it", U8(old), U8(target));
            else LOG_WARN("save import: the save in {} can't be put in {} ({})", U8(old), U8(target), no);
        }
    const fs::path ready = Beside(target, ".import-ready");
    std::error_code ec;
    if (!fs::exists(ready, ec)) return;
    std::string why;
    if (HasFiles(target))
    {
        // (the old save hadn't stepped aside yet: it stays, and what was to be imported is still where it came from)
        if (DropReady(target, why)) LOG_INFO("save import: an import into {} wasn't finished; the save there stays", U8(target));
        else LOG_WARN("save import: an import into {} wasn't finished; the save there stays, and {} can't be removed yet ({})", U8(target), U8(ready), why);
        return;
    }
    if (PutReady(ready, target, why)) LOG_INFO("save import: the import into {} is finished now", U8(target));
    else LOG_WARN("save import: the save imported into {} can't get its name yet ({}); it is {}", U8(target), why, U8(ready));
}

// The time of the newest file in a folder
static fs::file_time_type NewestIn(const fs::path& dir)
{
    fs::file_time_type newest = fs::file_time_type::min();
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (std::error_code e2; !it->is_directory(e2))
            if (const auto t = it->last_write_time(e2); !e2) newest = std::max(newest, t);
    return newest;
}

// waiting: as ImportGameCube's
static SaveImportResult ImportWii(const fs::path& source, const std::string& gameId, const fs::path& nandDir, const std::string& titles, bool waiting)
{
    SaveImport_Recover(gameId, nandDir, titles);
    SaveImportResult r;
    const std::string hex = TitleHex(gameId);
    std::error_code ec;
    fs::path data = WiiDataFolder(source, hex, titles);
    if (data.empty())
    {
        r.error = std::format("No save of this game ({}, Dolphin's folder title/{}/{}/data) in {}", gameId.substr(0, 4),
                              titles, hex, U8(source));
        return r;
    }
    fs::path target = WiiSaveIn(nandDir, titles, gameId);
    // what the save has: its files, relative to its data folder. Anything that isn't a folder
    // counts as a file: a save in a cloud-synced Documents folder (OneDrive) has files that are
    // reparse points, which the standard library doesn't call regular files, and before this
    // such a save "imported 0 files" (after the save that was here had been put aside, so the
    // game was left with none).
    std::vector<fs::path> dirs, files;
    std::string listError;
    {
        fs::recursive_directory_iterator it(data, ec), end;
        if (ec) listError = ec.message();
        for (; !ec && it != end; it.increment(ec))
        {
            std::error_code e2;
            fs::path rel = it->path().lexically_relative(data);
            if (it->is_directory(e2)) dirs.push_back(rel);
            else files.push_back(rel);
        }
        if (ec && listError.empty()) listError = ec.message();
    }
    if (files.empty() || !listError.empty())
    {
        r.failed += !listError.empty();
        r.error = listError.empty() ? std::format("Dolphin's save of this game has no files ({}); nothing imported", U8(data))
                                    : std::format("Couldn't read {} ({}); nothing imported", U8(data), listError);
        return r;
    }
    if (waiting && HasFiles(target) && NewestIn(target) >= NewestIn(data))
    {
        r.lines.push_back("the save here is newer than the one that waited; it stays");
        return r;
    }
    // the whole new save beside the old one. One file that can't be read or written stops it: part of a save, or files of two
    // saves mixed, is worse than the old one
    const fs::path fresh = OwnFolder(target, ".importing"), ready = Beside(target, ".import-ready");
    const auto stop = [&](const std::string& what) {
        std::error_code none;
        fs::remove_all(fresh, none);
        r.failed++;
        r.error = what + "; nothing imported, the save that was here is as it was";
        return r;
    };
    fs::create_directories(fresh, ec);
    if (ec) return stop(std::format("Couldn't make a folder for the new save ({})", ec.message()));
    for (const fs::path& d : dirs)
        if (fs::create_directories(fresh / d, ec); ec) return stop(std::format("{}: couldn't be made ({})", U8(d), ec.message()));
    std::string why;
    for (const fs::path& f : files)
    {
        std::vector<uint8_t> bytes;
        if (!SaveFile_Read(data / f, bytes)) return stop(std::format("{}: couldn't be read (does another program have it open?)", U8(f)));
        if (!WriteFile(fresh / f, bytes, why)) return stop(std::format("{}: couldn't be copied ({})", U8(f), why));
    }
    fs::path earlier;   // a ready one that is still there: an earlier import's, which couldn't get its name above. This one replaces it
    if (fs::exists(fs::symlink_status(ready, ec)))
    {
        earlier = OwnFolder(target, ".import-dropped");
        if (!SaveFile_Rename(ready, earlier, &why)) return stop(std::format("The save imported before this one isn't in its place yet ({}); close that program and import again", why));
    }
    if (!SaveFile_Rename(fresh, ready, &why))
    {
        if (std::string back; !earlier.empty()) SaveFile_Rename(earlier, ready, &back);
        return stop(std::format("The new save couldn't be finished ({})", why));
    }
    if (!earlier.empty()) fs::remove_all(earlier, ec);
    std::string held;   // (why the ready one can't be dropped: then it stays whole. With a save here it is dropped later)
    fs::path keep;
    if (HasFiles(target))
    {
        keep = KeepName(target);
        if (!SaveFile_Rename(target, keep, &why))
        {
            DropReady(target, held);
            return stop(std::format("Couldn't keep the save that's here aside ({})", why));
        }
    }
    if (!PutReady(ready, target, why))
    {
        std::string back;
        if (keep.empty() ? DropReady(target, held) : SaveFile_Rename(keep, target, &back))
        {
            if (!keep.empty()) DropReady(target, held);
            return stop(std::format("The new save couldn't be put in its place ({})", why));
        }
        // (nothing has the name now. The ready one gets it at the next try: SaveImport_Recover)
        r.failed++;
        if (keep.empty())
        {
            r.error = std::format("The new save couldn't be put in its place yet ({}); that is tried again when the game starts", why);
            return r;
        }
        r.error = std::format("The new save couldn't be put in its place yet ({}); that is tried again when the game starts. The save that was here is {}",
                              why, U8(keep));
        return r;
    }
    r.imported = (int)files.size();
    r.lines.push_back(std::format("imported {} files of the save from {}", r.imported, U8(data)));
    if (!keep.empty()) r.lines.push_back(std::format("the save that was here was kept as {}", U8(keep.filename())));
    LOG_INFO("save import: Wii save of {} ({} files) from {}", gameId, r.imported, U8(data));
    return r;
}

SaveImportResult SaveImport_Wii(const fs::path& source, const std::string& gameId, const fs::path& nandDir, const std::string& titles)
{
    return ImportWii(source, gameId, nandDir, titles, false);
}

std::vector<fs::path> SaveImport_DolphinSources(const std::string& gameId, bool wii)
{
    std::vector<fs::path> out;
    fs::path user = Platform_DolphinUserDir();
    std::error_code ec;
    if (user.empty() || !fs::is_directory(user, ec)) return out;
    if (wii)
    {
        for (const char* titles : { kWiiDiscTitles, kWiiChannelDiscTitles })
            if (fs::path data = WiiSaveIn(user / "Wii", titles, gameId); fs::is_directory(data, ec) && !fs::is_empty(data, ec)) out.push_back(data);
        return out;
    }
    const std::string code = gameId.substr(0, 4), region = gci::RegionFolder(gameId);
    std::vector<std::string> notes;
    // GCI folder mode (GC/<region>/Card A, Card B): the folders with a save of this game
    for (const char* slot : { "Card A", "Card B" })
    {
        gci::Folder f;
        f.dir = user / "GC" / region / slot;
        f.gameCode = code;
        if (!f.Load(notes).empty()) out.push_back(f.dir);
    }
    // memory card files (GC/MemoryCardA.USA.raw, Dolphin's default) with a save of this game
    for (const char* slot : { "A", "B" })
    {
        fs::path card = user / "GC" / std::format("MemoryCard{}.{}.raw", slot, region);
        std::vector<gci::File> saves;
        if (fs::exists(card, ec) && !fs::is_directory(card, ec) && CardSaves(ReadFile(card), saves, notes) &&
            std::any_of(saves.begin(), saves.end(), [&](const gci::File& s) { return s.GameCode() == code; }))
            out.push_back(card);
    }
    return out;
}

namespace
{
// The GameCube games (first 4 characters of their game IDs) whose saves a file or folder holds,
// read as SaveImport_GameCube reads it; error: why a lone file can't be used. unreadable: files that can't be read now
std::vector<std::string> GameCubeSaveCodes(const fs::path& source, std::string& error, std::vector<fs::path>& unreadable)
{
    std::vector<std::string> codes;
    std::vector<std::string> notes;
    std::error_code ec;
    auto add = [&](const std::string& c) {
        if (PlainGameCode(c) && std::find(codes.begin(), codes.end(), c) == codes.end()) codes.push_back(c);
    };
    auto takeFile = [&](const fs::path& p, bool alone) {
        std::vector<uint8_t> bytes;
        if (!SaveFile_Read(p, bytes))
        {
            unreadable.push_back(p);
            return;
        }
        std::vector<gci::File> card;
        if ((IsCardImageExt(Lower(U8(p.extension()))) || bytes.size() % gci::kBlockSize == 0) && CardSaves(bytes, card, notes))
        {
            for (const gci::File& f : card) add(f.GameCode());
            return;
        }
        gci::File f;
        std::string why;
        if (gci::ParseSaveFile(bytes, f, why)) add(f.GameCode());
        else if (alone) error = std::format("{}: {}", U8(p.filename()), why);
    };
    if (fs::is_directory(source, ec))
    {
        for (const auto& e : fs::directory_iterator(source, ec))
        {
            std::string ext = Lower(U8(e.path().extension()));
            if (!e.is_directory(ec) && (ext == ".gci" || ext == ".gcs" || ext == ".sav")) takeFile(e.path(), false);
        }
    }
    else
        takeFile(source, true);
    return codes;
}
}   // namespace

std::vector<SaveImportGame> SaveImport_Games(const std::vector<fs::path>& installs, std::string (*titleOf)(const std::string&),
                                             fs::path (*nandOf)(const fs::path&))
{
    std::vector<SaveImportGame> games;
    for (const fs::path& install : installs)
    {
        SaveImportGame g;
        if (!SaveImport_DiscId(install, g.id, g.wii)) continue;
        if (std::any_of(games.begin(), games.end(), [&](const SaveImportGame& o) { return o.id == g.id; })) continue;
        g.title = titleOf ? titleOf(g.id) : "";
        if (g.title.empty()) g.title = g.id;
        g.nand = nandOf(install);
        if (g.wii) g.titles = Wii_TitlesFolder(install, g.id);
        games.push_back(std::move(g));
    }
    return games;
}

// Dolphin's whole user folder (or its GC folder) picked for GameCube saves: its GCI folders
// (GC/<region>/Card A, Card B) and its memory card files (GC/MemoryCard*.raw), each a source
// SaveImport_All reads. Empty: source isn't one.
static std::vector<fs::path> DolphinGameCubeSources(const fs::path& source)
{
    std::vector<fs::path> out;
    std::error_code ec;
    fs::path gc = source / "GC";
    if (!fs::is_directory(gc, ec))
    {
        if (Lower(U8(source.filename())) != "gc") return out;
        gc = source;
    }
    for (const auto& e : fs::directory_iterator(gc, ec))
    {
        std::string name = U8(e.path().filename());
        if (e.is_directory(ec))
        {
            for (const char* slot : { "Card A", "Card B" })
                if (fs::is_directory(e.path() / slot, ec)) out.push_back(e.path() / slot);
        }
        else if (Lower(name).starts_with("memorycard") && IsCardImageExt(Lower(U8(e.path().extension()))))
            out.push_back(e.path());
    }
    return out;
}

// A waiting folder whose saves have been brought in: noted in it, then renamed <code>.imported (not deleted: a second copy). The
// note is for when the rename fails, so that the next start tries only that again
static bool IsUsed(const fs::path& dir)
{
    std::error_code ec;
    return fs::exists(dir / "imported.txt", ec);
}
static void PutUsedAway(const fs::path& dir)
{
    std::string why;
    std::error_code ec;
    const std::string note = "These saves are in the game's own saves. This folder is only a second copy.\n";
    if (!IsUsed(dir) && !SaveFile_Replace(dir / "imported.txt", note.data(), note.size(), &why))
        LOG_WARN("save import: {} couldn't be marked as used ({})", U8(dir), why);
    fs::path done = Beside(dir, ".imported");
    for (int i = 2; fs::exists(done, ec); i++) done = Beside(dir, std::format(".imported{}", i).c_str());
    if (!SaveFile_Rename(dir, done, &why)) LOG_WARN("save import: {} couldn't be renamed ({})", U8(dir), why);
}

SaveImportResult SaveImport_All(const fs::path& source, const std::vector<SaveImportGame>& games, bool wii,
                                const fs::path& waitingDir)
{
    // Dolphin's whole folder for GameCube saves: each of its GCI folders and memory cards in turn
    // (its Wii saves are found inside it already: WiiDataFolder)
    if (!wii)
        if (std::vector<fs::path> parts = DolphinGameCubeSources(source); !parts.empty())
        {
            SaveImportResult all;
            for (const fs::path& part : parts)
            {
                SaveImportResult one = SaveImport_All(part, games, false, waitingDir);
                if (one.imported == 0 && !one.error.empty()) continue;   // (an empty card or folder. One that can't be read has lines, no error)
                all.imported += one.imported;
                all.failed += one.failed;
                all.lines.push_back(std::format("From {}:", U8(part.lexically_relative(source))));
                for (const std::string& l : one.lines) all.lines.push_back("  " + l);
            }
            if (all.imported == 0 && all.lines.empty())
                all.error = std::format("Dolphin's folder {} has no GameCube saves", U8(source));
            return all;
        }
    SaveImportResult r;
    std::vector<fs::path> unreadable;
    std::vector<std::string> codes = wii ? WiiSaveCodes(source) : GameCubeSaveCodes(source, r.error, unreadable);
    if (!r.error.empty()) return r;
    if (codes.empty() && !unreadable.empty())   // (with codes each game's import says it)
    {
        r.failed = (int)unreadable.size();
        for (const fs::path& p : unreadable)
            r.lines.push_back(std::format("{}: couldn't be read (does another program have it open?); not imported", U8(p.filename())));
        return r;
    }
    if (codes.empty())
    {
        r.error = wii ? std::format("No Wii save in {} (Dolphin keeps them in Wii/title/00010000 or 00010004/<the game's ID in hex>/data)",
                                    U8(source))
                      : std::format("{} has no GameCube saves", U8(source.filename()));
        return r;
    }
    std::vector<std::string> notInstalled;
    for (const std::string& code : codes)
    {
        bool found = false;
        for (const SaveImportGame& g : games)
        {
            if (g.wii != wii || g.id.compare(0, 4, code) != 0) continue;
            found = true;
            SaveImportResult one = wii ? SaveImport_Wii(source, g.id, g.nand, g.titles) : SaveImport_GameCube(source, g.id, g.nand);
            r.imported += one.imported;
            r.failed += one.failed;
            r.lines.push_back(g.title == g.id ? g.id + ":" : std::format("{} ({}):", g.title, g.id));
            if (!one.error.empty()) r.lines.push_back("  " + one.error);
            for (const std::string& l : one.lines)
                if (l.rfind("(", 0) != 0) r.lines.push_back("  " + l);   // (not "saves of other games were left out")
        }
        if (!found) notInstalled.push_back(code);
    }
    if (!notInstalled.empty() && !waitingDir.empty())
    {
        // games not installed (yet): their saves wait in a folder of their own, the way the
        // game's own saves are laid out, until it is installed and started (TakeWaiting)
        for (const std::string& code : notInstalled)
        {
            const fs::path place = waitingDir / code, nand = place / "nand";
            if (IsUsed(place))   // (from an earlier time: these are new ones, so the note must go)
            {
                PutUsedAway(place);
                std::error_code none;
                fs::remove(place / "imported.txt", none);
            }
            SaveImportResult one = wii ? SaveImport_Wii(source, code, nand) : SaveImport_GameCube(source, code, nand);
            r.imported += one.imported;
            r.failed += one.failed;
            r.lines.push_back(std::format("{} (not installed: kept until it is installed and started):", code));
            if (!one.error.empty()) r.lines.push_back("  " + one.error);
            for (const std::string& l : one.lines)
                if (l.rfind("(", 0) != 0) r.lines.push_back("  " + l);
        }
        notInstalled.clear();
    }
    if (!notInstalled.empty())
    {
        std::string list;
        for (const std::string& c : notInstalled) list += (list.empty() ? "" : ", ") + c;
        r.lines.push_back(std::format("Left out, not installed here: saves of {}", list));
    }
    if (r.imported == 0 && notInstalled.size() == codes.size())
        r.error = "None of these saves is of a game installed here.";
    return r;
}

fs::path SaveImport_WaitingDir() { return Platform_UserDir() / "saves_waiting"; }

int SaveImport_TakeWaiting(const std::string& gameId, const fs::path& nandDir, const std::string& titles)
{
    if (gameId.size() < 4) return 0;
    SaveImport_Recover(gameId, nandDir, titles);
    const std::string code = gameId.substr(0, 4);
    fs::path dir = SaveImport_WaitingDir() / code;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return 0;
    if (IsUsed(dir))
    {
        PutUsedAway(dir);
        return 0;
    }
    fs::path nand = dir / "nand";
    SaveImportResult gc, wii;
    fs::path card = nand / "memcard" / gci::RegionFolder(gameId) / "Card A";
    if (fs::is_directory(card, ec)) gc = ImportGameCube(card, gameId, nandDir, true);
    // (while a save waits nobody knows the disc's title ID: it lies in the ordinary folder)
    fs::path title = WiiSaveIn(nand, kWiiDiscTitles, gameId).parent_path();
    if (fs::is_directory(title, ec))
    {
        SaveImport_Recover(gameId, nand);   // (the import into the waiting folder may have been cut off as well)
        wii = ImportWii(title, gameId, nandDir, titles, true);
    }
    for (const SaveImportResult* one : { &gc, &wii })
    {
        if (!one->error.empty()) LOG_WARN("save import: waiting saves of {}: {}", code, one->error);
        for (const std::string& l : one->lines) LOG_INFO("save import: {}", l);
    }
    int n = gc.imported + wii.imported;
    // done with them, unless one couldn't be read or written: then the next start tries again, and what the game has saved
    // until then stays
    if (gc.failed + wii.failed == 0) PutUsedAway(dir);
    if (n > 0) LOG_INFO("save import: {} saves of {} imported before it was installed are in its saves now", n, gameId);
    return n;
}

std::vector<std::pair<size_t, fs::path>> SaveImport_DolphinFound(const std::vector<SaveImportGame>& games, bool wii)
{
    std::vector<std::pair<size_t, fs::path>> out;
    for (size_t i = 0; i < games.size(); i++)
        if (games[i].wii == wii)
            for (const fs::path& p : SaveImport_DolphinSources(games[i].id, wii)) out.emplace_back(i, p);
    return out;
}

fs::path SaveImport_SaveFolder(const SaveImportGame& game)
{
    if (game.wii) SaveImport_Recover(game.id, game.nand, game.titles);
    fs::path p = game.wii ? WiiSaveIn(game.nand, game.titles, game.id)
                          : game.nand / "memcard" / gci::RegionFolder(game.id) / "Card A";
    std::error_code ec;
    return fs::is_directory(p, ec) ? p : game.nand;
}

int SaveImport_SaveCount(const SaveImportGame& game)
{
    fs::path dir = SaveImport_SaveFolder(game);
    if (dir == game.nand) return 0;   // (no save folder yet)
    int n = 0;
    std::error_code ec;
    if (game.wii)
    {
        for (const auto& e : fs::recursive_directory_iterator(dir, ec))
            if (e.is_regular_file(ec)) n++;
    }
    else
        for (const auto& e : fs::directory_iterator(dir, ec))
            if (e.is_regular_file(ec) && Lower(U8(e.path().extension())) == ".gci") n++;
    return n;
}
