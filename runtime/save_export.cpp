// SPDX-License-Identifier: GPL-3.0-or-later
// Saves out to Dolphin's layouts (save_export.h). The memory card file is written as Dolphin's
// Memory Card Manager writes a card after an import (GCMemcard: the saves read from the card's
// directory and allocation table, put back one after another on a freshly formatted card with
// the same header), with this program's card code (hw/gci_folder.h).
#include "save_export.h"
#include "hw/gci_folder.h"
#include "platform/platform.h"
#include "platform/save_file.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <fstream>
#include <map>
#include <set>

namespace fs = std::filesystem;

namespace
{
std::string U8(const fs::path& p)
{
    std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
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
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    return SaveFile_Replace(p, bytes, &why);
}

// A name next to p that isn't taken: "<p>.before-export", then "<p>.before-export-2", ...
fs::path KeepName(const fs::path& p)
{
    std::error_code ec;
    for (int n = 1;; n++)
    {
        fs::path k = p;
        k += n == 1 ? ".before-export" : std::format(".before-export-{}", n);
        if (!fs::exists(k, ec)) return k;
    }
}

// One file out: the same file already there is left alone; a different one is kept aside first
// (true: it's there now)
bool PutFile(const fs::path& path, const std::vector<uint8_t>& bytes, SaveExportResult& r)
{
    std::error_code ec;
    fs::path keep;   // where the file that was there went (empty: there was none)
    if (fs::exists(path, ec))
    {
        std::vector<uint8_t> before;
        if (!SaveFile_Read(path, before))
        {
            r.lines.push_back(std::format("{}: what is there can't be read ({}); not replaced", U8(path.filename()),
                                          fs::is_directory(path, ec) ? "it is a folder" : "does another program have it open?"));
            r.failed++;
            return false;
        }
        if (before == bytes)
        {
            r.lines.push_back(std::format("{}: already there, the same", U8(path.filename())));
            return true;
        }
        // A copy, not a rename: until the new one is whole under its name, the old one stays there. (Renamed
        // away first, there was no file under the name if the program was ended just then.)
        std::string whyNot;
        keep = KeepName(path);
        if (!WriteFile(keep, before, whyNot))
        {
            r.lines.push_back(std::format("{}: the file there couldn't be kept aside ({}); not replaced", U8(path.filename()), whyNot));
            r.failed++;
            return false;
        }
        std::error_code time;
        if (const auto t = fs::last_write_time(path, time); !time) fs::last_write_time(keep, t, time);
    }
    std::string why;
    if (!WriteFile(path, bytes, why))
    {
        r.lines.push_back(std::format("{}: couldn't be written ({})", U8(path), why));
        if (!keep.empty()) fs::remove(keep, ec);   // (the file that was here is still under its name)
        r.failed++;
        return false;
    }
    if (!keep.empty()) r.lines.push_back(std::format("{}: the file there was kept as {}", U8(path.filename()), U8(keep.filename())));
    return true;
}

// the 8 hex digits of a Wii title's second half: the game ID's first 4 characters ("RSBE" -> 52534245)
std::string TitleHex(const std::string& gameId)
{
    std::string h;
    for (size_t i = 0; i < 4 && i < gameId.size(); i++) h += std::format("{:02x}", (unsigned char)gameId[i]);
    return h;
}

// A GameCube game's saves: the .gci files of its card folder
std::vector<gci::File> GameCubeSaves(const SaveImportGame& game, std::vector<std::string>& notes)
{
    gci::Folder f;
    f.dir = game.nand / "memcard" / gci::RegionFolder(game.id) / "Card A";
    f.gameCode = game.id.substr(0, 4);
    std::error_code ec;
    if (!fs::is_directory(f.dir, ec)) return {};
    return f.Load(notes);
}

// The GameCube saves as .gci files into a GCI folder (Dolphin's GC/<region>/Card A)
void PutGcis(const std::vector<gci::File>& saves, const fs::path& dir, SaveExportResult& r)
{
    for (const gci::File& s : saves)
        if (PutFile(dir / s.DolphinName(), s.Bytes(), r))
        {
            r.exported++;
            r.lines.push_back(std::format("{} ({} blocks)", U8(dir.filename() / s.DolphinName()), s.BlockCount()));
        }
}

// Dolphin's default memory card: 2043 blocks (128 Mbit, 16 MiB)
constexpr uint16_t kNewCardMbit = 128;
constexpr size_t kNewCardSize = (size_t)kNewCardMbit * 1024 * 1024 / 8;

// Puts saves on a memory card file (Dolphin's MemoryCardA.<region>.raw), made as Dolphin's
// default card when it isn't there. The saves already on it stay; one of the same game, maker
// and file name is replaced. The card is written again whole with its own header (its serial
// number: some games tie their saves to it), and the old file kept aside.
bool PutOnCard(const fs::path& card, const std::vector<gci::File>& saves, SaveExportResult& r)
{
    std::error_code ec;
    std::vector<uint8_t> old;
    std::vector<gci::File> on;
    std::vector<std::string> notes;
    const bool existed = fs::is_regular_file(card, ec);
    if (existed)
    {
        old = ReadFile(card);
        if (old.size() < gci::kBlockSize * gci::kFirstDataBlock || old.size() % gci::kBlockSize ||
            !gci::ReadCard(old.data(), old.size(), on, notes))
        {
            r.lines.push_back(std::format("{}: not a formatted memory card; left as it is", U8(card.filename())));
            return false;
        }
    }
    else
    {
        old.assign(kNewCardSize, 0xFF);
        const uint8_t flashId[12] = {};
        gci::FormatCard(old.data(), old.size(), kNewCardMbit, flashId);
    }
    // the saves on the card, with this game's replacing the same ones
    std::map<std::string, size_t> at;
    for (size_t i = 0; i < on.size(); i++) at[on[i].Key()] = i;
    int changed = 0;
    for (const gci::File& s : saves)
    {
        auto it = at.find(s.Key());
        if (it == at.end())
        {
            at[s.Key()] = on.size();
            on.push_back(s);
            changed++;
        }
        else if (on[it->second].Bytes() != s.Bytes())
        {
            on[it->second] = s;
            changed++;
        }
    }
    if (!changed && existed)
    {
        r.lines.push_back(std::format("{}: has these saves already", U8(card.filename())));
        return true;
    }
    // (they must all fit: 127 entries, and the card's data blocks)
    uint32_t blocks = 0;
    for (const gci::File& s : on) blocks += s.BlockCount();
    const uint32_t room = (uint32_t)(old.size() / gci::kBlockSize) - gci::kFirstDataBlock;
    if (on.size() > (size_t)gci::kMaxEntries || blocks > room)
    {
        r.lines.push_back(std::format("{}: not enough room ({} saves, {} blocks of {}); left as it is", U8(card.filename()),
                                      on.size(), blocks, room));
        return false;
    }
    std::vector<uint8_t> out(old.size(), 0xFF);
    memcpy(out.data(), old.data(), gci::kBlockSize);   // the card's header, as it was
    gci::FormatTables(out.data(), out.size());
    gci::WriteCard(out.data(), out.size(), on, notes);
    for (const std::string& n : notes) r.lines.push_back(std::format("{}: {}", U8(card.filename()), n));
    if (!PutFile(card, out, r)) return false;
    r.lines.push_back(std::format("{}: {} of its {} saves written ({} blocks used)", U8(card.filename()), changed, on.size(),
                                  blocks));
    return true;
}

// The files of a folder and of those in it, by their names from there on, and the folders. False: one of them (bad) can't be read, or
// the list breaks off
using Files = std::map<fs::path, std::vector<uint8_t>>;
bool ReadFolder(const fs::path& dir, Files& files, std::vector<fs::path>& dirs, std::string& bad)
{
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    {
        std::error_code e2;
        const fs::path rel = it->path().lexically_relative(dir);
        if (it->is_directory(e2)) dirs.push_back(rel);
        else if (!SaveFile_Read(it->path(), files[rel]))
        {
            bad = U8(rel);
            return false;
        }
    }
    if (ec) bad = "the folder";
    return !ec;
}

// A folder of our own for the new save beside Dolphin's: <data>.exporting, or -2, ... Earlier ones go first, as far as they can be deleted
fs::path OwnFolder(const fs::path& data)
{
    std::error_code ec;
    for (int n = 1;; n++)
    {
        fs::path own = data;
        own += n == 1 ? ".exporting" : std::format(".exporting-{}", n);
        fs::remove_all(own, ec);
        if (!fs::exists(fs::symlink_status(own, ec))) return own;
    }
}

// A Wii game's save folder into a Dolphin NAND (its title/00010000/<hex>/data). Its files belong together, so the folder is replaced
// whole: the new one is written beside the one there, which then steps aside (.before-export), and the new one gets its name. When
// anything fails before that, or another program has a file there open (Windows renames no such folder), nothing has changed
void PutWii(const SaveImportGame& game, const fs::path& root, SaveExportResult& r)
{
    const std::string hex = TitleHex(game.id);
    SaveImport_Recover(game.id, game.nand);
    const fs::path from = game.nand / "title" / "00010000" / hex / "data";
    fs::path to = root / "Wii" / "title" / "00010000" / hex / "data";
    std::error_code ec;
    if (!fs::is_directory(from, ec)) return;
    if (fs::path real = fs::canonical(to, ec); !ec) to = real;   // (a link to a folder elsewhere stays one)
    const std::string name = std::format("{} ({})", game.id, game.title);
    const auto stop = [&](const std::string& why) {
        r.lines.push_back(name + ": " + why);
        r.failed++;
    };
    // all of the save is read before anything is written: one file that can't be read (another program has it open) must not become an
    // empty one in Dolphin's folder
    Files files, there;
    std::vector<fs::path> dirs, theirDirs;
    std::string bad, why;
    if (!ReadFolder(from, files, dirs, bad))
        return stop(std::format("{} couldn't be read (does another program have it open?); nothing of this save exported", bad));
    if (files.empty()) return;
    if (fs::is_directory(to, ec) && ReadFolder(to, there, theirDirs, bad) && there == files)
    {
        r.exported += (int)files.size();
        r.lines.push_back(name + ": already there, the same");
        return;
    }
    const fs::path fresh = OwnFolder(to);
    const auto unmade = [&](const std::string& what) {
        std::error_code none;
        fs::remove_all(fresh, none);
        stop(what + "; nothing was changed there");
    };
    fs::create_directories(fresh, ec);
    for (const fs::path& d : dirs)
        if (!ec) fs::create_directories(fresh / d, ec);
    if (ec) return unmade(std::format("no folder could be made in {} ({})", U8(to.parent_path()), ec.message()));
    for (const auto& [rel, bytes] : files)
        if (!WriteFile(fresh / rel, bytes, why)) return unmade(std::format("{} couldn't be written ({})", U8(rel), why));
    fs::path keep;   // where the save that was there went (empty: there was none)
    if (fs::is_directory(to, ec) && fs::is_empty(to, ec)) fs::remove(to, ec);   // (nothing to keep)
    if (fs::exists(fs::symlink_status(to, ec)))
    {
        keep = KeepName(to);
        if (!SaveFile_Rename(to, keep, &why))
            return unmade(std::format("the save in {} couldn't be replaced ({}; is Dolphin running?)", U8(to), why));
    }
    if (!SaveFile_Rename(fresh, to, &why))
    {
        std::string back;
        if (keep.empty() || SaveFile_Rename(keep, to, &back)) return unmade(std::format("the new save couldn't be put in its place in {} ({})", U8(to.parent_path()), why));
        return stop(std::format("neither save has its name in {} now ({}): rename {} to {} for the one that was there, or {} for the new one",
                                U8(to.parent_path()), why, U8(keep.filename()), U8(to.filename()), U8(fresh.filename())));
    }
    r.exported += (int)files.size();
    r.lines.push_back(std::format("{}: {} files of the save", name, files.size()));
    if (!keep.empty()) r.lines.push_back(std::format("{}: the save there was kept as {}", name, U8(keep.filename())));
}

// What the player reads first when nothing came of it: not "Exported 0 files"
SaveExportResult Told(SaveExportResult r)
{
    if (!r.exported && r.failed && r.error.empty()) r.error = "Nothing was exported.";
    return r;
}
}   // namespace

SaveExportResult SaveExport_Game(const SaveImportGame& game, const fs::path& dest)
{
    SaveExportResult r;
    if (game.wii) PutWii(game, dest, r);
    else
    {
        std::vector<std::string> notes;
        std::vector<gci::File> saves = GameCubeSaves(game, notes);
        PutGcis(saves, dest / "GC" / gci::RegionFolder(game.id) / "Card A", r);
        for (const std::string& n : notes) r.lines.push_back(n);
    }
    if (!r.exported && r.lines.empty()) r.error = game.title + " has no saves here yet.";
    return Told(r);
}

SaveExportResult SaveExport_All(const std::vector<SaveImportGame>& games, bool wii, const fs::path& dest)
{
    SaveExportResult r;
    std::map<std::string, std::vector<gci::File>> byRegion;   // GameCube: every save, for each region's card
    for (const SaveImportGame& g : games)
    {
        if (g.wii != wii) continue;
        if (wii)
        {
            PutWii(g, dest, r);
            continue;
        }
        std::vector<std::string> notes;
        std::vector<gci::File> saves = GameCubeSaves(g, notes);
        PutGcis(saves, dest / "GC" / gci::RegionFolder(g.id) / "Card A", r);
        for (const std::string& n : notes) r.lines.push_back(n);
        auto& all = byRegion[gci::RegionFolder(g.id)];
        all.insert(all.end(), saves.begin(), saves.end());
    }
    for (const auto& [region, saves] : byRegion)
        if (!saves.empty()) PutOnCard(dest / "GC" / std::format("MemoryCardA.{}.raw", region), saves, r);
    if (!r.exported && r.lines.empty()) r.error = "No saves to export yet.";
    return Told(r);
}

SaveExportResult SaveExport_ToDolphin(const SaveImportGame& game)
{
    SaveExportResult r;
    const fs::path user = Platform_DolphinUserDir();
    std::error_code ec;
    if (user.empty() || !fs::is_directory(user, ec))
    {
        r.error = "Dolphin's user folder wasn't found on this computer.";
        return r;
    }
    if (game.wii)
    {
        PutWii(game, user, r);
        if (!r.exported && r.lines.empty()) r.error = game.title + " has no saves here yet.";
        return Told(r);
    }
    std::vector<std::string> notes;
    std::vector<gci::File> saves = GameCubeSaves(game, notes);
    for (const std::string& n : notes) r.lines.push_back(n);
    if (saves.empty())
    {
        r.error = game.title + " has no saves here yet.";
        return Told(r);
    }
    const std::string region = gci::RegionFolder(game.id);
    // Dolphin's memory card file (its default for slot A), and its GCI folder when it uses one
    if (PutOnCard(user / "GC" / std::format("MemoryCardA.{}.raw", region), saves, r)) r.exported = (int)saves.size();
    const fs::path gciDir = user / "GC" / region / "Card A";
    if (fs::is_directory(gciDir, ec))
    {
        SaveExportResult g;
        PutGcis(saves, gciDir, g);
        r.lines.insert(r.lines.end(), g.lines.begin(), g.lines.end());
        r.exported = std::max(r.exported, g.exported);
        r.failed += g.failed;
    }
    return Told(r);
}
