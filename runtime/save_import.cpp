// SPDX-License-Identifier: GPL-2.0-only
// Save import (save_import.h), following Dolphin's GCMemcardManager import (GCMemcardUtils
// ReadSavefile for the file formats; a save of the same game, maker and file name replaces the
// one there) and its Wii save import, which copies a title's data folder into the NAND.
#include "save_import.h"
#include "hw/gci_folder.h"
#include "log.h"
#include "platform/platform.h"

#include <algorithm>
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
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
}

// written to a temporary file, then renamed over the target (a crash never leaves half a save)
bool WriteFile(const fs::path& p, const std::vector<uint8_t>& bytes)
{
    fs::path tmp = p;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f.write((const char*)bytes.data(), (std::streamsize)bytes.size())) return false;
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);
    return !ec;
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

// The saves of a memory card image, false when it isn't one (an unformatted or unknown file)
bool CardSaves(const std::vector<uint8_t>& bytes, std::vector<gci::File>& out, std::vector<std::string>& notes)
{
    // (a card has at least its 5 system blocks, in whole blocks: 4 Mbit 59-block cards and up)
    if (bytes.size() < gci::kBlockSize * gci::kFirstDataBlock || bytes.size() % gci::kBlockSize) return false;
    return gci::ReadCard(bytes.data(), bytes.size(), out, notes);
}

// One save into the game's card folder: replaces the save of the same game, maker and file
// name (its old file kept as .before-import), or is added as Dolphin names it
void PutSave(const gci::File& save, gci::Folder& folder, SaveImportResult& r)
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
    if (fs::exists(path, ec))
    {
        fs::path keep = KeepName(path);
        fs::rename(path, keep, ec);
        if (ec)
        {
            r.lines.push_back(std::format("{}: couldn't keep the old save aside ({}); not replaced", U8(path.filename()),
                                          ec.message()));
            return;
        }
        r.lines.push_back(std::format("{}: the save here was kept as {}", U8(path.filename()), U8(keep.filename())));
    }
    if (!WriteFile(path, bytes))
    {
        r.lines.push_back(std::format("{}: couldn't be written", U8(path)));
        return;
    }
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

SaveImportResult SaveImport_GameCube(const fs::path& source, const std::string& gameId, const fs::path& nandDir)
{
    SaveImportResult r;
    const std::string code = gameId.substr(0, 4);
    gci::Folder folder;
    folder.dir = nandDir / "memcard" / gci::RegionFolder(gameId) / "Card A";
    folder.gameCode = code;
    std::vector<std::string> notes;
    folder.Load(notes);   // (the saves already here, so one of the same name is replaced)

    // what the source holds: saves, by where they came from
    std::vector<std::pair<std::string, gci::File>> saves;
    int otherGames = 0;
    std::error_code ec;
    auto takeFile = [&](const fs::path& p, bool alone) {
        std::vector<uint8_t> bytes = ReadFile(p);
        std::string ext = Lower(U8(p.extension()));
        std::vector<gci::File> card;
        if ((IsCardImageExt(ext) || bytes.size() % gci::kBlockSize == 0) && CardSaves(bytes, card, notes))
        {
            for (gci::File& f : card)
                if (f.GameCode() == code) saves.emplace_back(U8(p.filename()), std::move(f));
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
        saves.emplace_back(U8(p.filename()), std::move(f));
    };
    if (fs::is_directory(source, ec))
    {
        // a folder of saves (Dolphin's GCI folder): its .gci, .gcs and .sav files
        for (const auto& e : fs::directory_iterator(source, ec))
        {
            std::string ext = Lower(U8(e.path().extension()));
            if (e.is_regular_file(ec) && (ext == ".gci" || ext == ".gcs" || ext == ".sav")) takeFile(e.path(), false);
        }
    }
    else
        takeFile(source, true);
    if (!r.error.empty()) return r;
    if (saves.empty())
    {
        r.error = otherGames ? std::format("{} has saves of other games only, none of this one ({})", U8(source.filename()), code)
                             : std::format("{} has no GameCube saves", U8(source.filename()));
        return r;
    }
    for (const auto& [from, save] : saves) PutSave(save, folder, r);
    if (otherGames) r.lines.push_back(std::format("({} saves of other games were left out)", otherGames));
    for (const std::string& n : notes) r.lines.push_back(n);
    LOG_INFO("save import: {} GameCube saves from {} into {}", r.imported, U8(source), U8(folder.dir));
    return r;
}

SaveImportResult SaveImport_Wii(const fs::path& source, const std::string& gameId, const fs::path& nandDir)
{
    SaveImportResult r;
    const std::string hex = TitleHex(gameId);
    // the game's data folder, wherever in Dolphin's layout the player pointed
    const fs::path candidates[] = {
        source,                                                  // .../<hex>/data itself
        source / "data",                                         // .../<hex>
        source / hex / "data",                                   // .../title/00010000
        source / "title" / "00010000" / hex / "data",            // Dolphin's Wii folder (its NAND)
        source / "Wii" / "title" / "00010000" / hex / "data",    // Dolphin's user folder
    };
    std::error_code ec;
    fs::path data;
    // (a data folder counts only inside this game's <hex> folder: another game's is never taken)
    for (const fs::path& c : candidates)
        if (Lower(U8(c.filename())) == "data" && Lower(U8(c.parent_path().filename())) == hex && fs::is_directory(c, ec))
        {
            data = c;
            break;
        }
    if (data.empty())
    {
        r.error = std::format("No save of this game ({}, Dolphin's folder title/00010000/{}/data) in {}", gameId.substr(0, 4),
                              hex, U8(source));
        return r;
    }
    fs::path target = nandDir / "title" / "00010000" / hex / "data";
    if (fs::is_directory(target, ec) && !fs::is_empty(target, ec))
    {
        fs::path keep = KeepName(target);
        fs::rename(target, keep, ec);
        if (ec)
        {
            r.error = std::format("Couldn't keep the save that's here aside ({}); nothing imported", ec.message());
            return r;
        }
        r.lines.push_back(std::format("the save that was here was kept as {}", U8(keep.filename())));
    }
    fs::create_directories(target, ec);
    for (const auto& e : fs::recursive_directory_iterator(data, ec))
    {
        fs::path to = target / fs::relative(e.path(), data, ec);
        if (e.is_directory(ec)) fs::create_directories(to, ec);
        else if (e.is_regular_file(ec))
        {
            fs::copy_file(e.path(), to, fs::copy_options::overwrite_existing, ec);
            if (ec) r.lines.push_back(std::format("{}: couldn't be copied ({})", U8(e.path().filename()), ec.message()));
            else r.imported++;
        }
    }
    r.lines.insert(r.lines.begin(), std::format("imported {} files of the save from {}", r.imported, U8(data)));
    LOG_INFO("save import: Wii save of {} ({} files) from {}", gameId, r.imported, U8(data));
    return r;
}

std::vector<fs::path> SaveImport_DolphinSources(const std::string& gameId, bool wii)
{
    std::vector<fs::path> out;
    fs::path user = Platform_DolphinUserDir();
    std::error_code ec;
    if (user.empty() || !fs::is_directory(user, ec)) return out;
    if (wii)
    {
        fs::path data = user / "Wii" / "title" / "00010000" / TitleHex(gameId) / "data";
        if (fs::is_directory(data, ec) && !fs::is_empty(data, ec)) out.push_back(data);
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
        if (fs::is_regular_file(card, ec) && CardSaves(ReadFile(card), saves, notes) &&
            std::any_of(saves.begin(), saves.end(), [&](const gci::File& s) { return s.GameCode() == code; }))
            out.push_back(card);
    }
    return out;
}
