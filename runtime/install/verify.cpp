// SPDX-License-Identifier: GPL-3.0-or-later
#include "verify.h"
#include "game.h"
#include "releases.h"
#include "rom_games.h"
#include "rom_sets.h"
#include "../platform/sha1.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <format>
#include <map>
#include <span>
#include <vector>

namespace fs = std::filesystem;

namespace
{
// n bytes as lowercase hex
std::string Hex(const uint8_t* bytes, size_t n)
{
    static const char kDigits[] = "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; i++)
    {
        s += kDigits[bytes[i] >> 4];
        s += kDigits[bytes[i] & 15];
    }
    return s;
}

// SHA-1 of a file as hex. With a progress object the bytes read are counted, and a cancel
// stops the reading: the result is then false. False too if the file can't be opened (hex
// is left as it was).
bool FileDigestWithProgress(const fs::path& path, std::string& hex, VerifyProgress* progress)
{
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    Sha1 sha;
    if (!sha.Ok())
    {
        fclose(f);
        return false;
    }
    bool ok = true;
    std::vector<uint8_t> buf(1 << 20);   // read 1 MiB at a time
    for (size_t n; (n = fread(buf.data(), 1, buf.size(), f)) > 0;)
    {
        sha.Update(buf.data(), n);
        if (progress)
        {
            progress->done += n;
            if (progress->cancel)
            {
                ok = false;   // stopped by the caller
                break;
            }
        }
    }
    uint8_t digest[20];
    sha.Final(digest);
    fclose(f);
    hex = Hex(digest, sizeof(digest));
    return ok;
}

// the manifest entry of a release for this path, or null
const KnownFile* Find(const GameRelease& edition, const char* soughtName)
{
    const std::span<const KnownFile> manifestEntries(edition.files, edition.fileCount);
    const auto matchingEntry = std::find_if(manifestEntries.begin(), manifestEntries.end(),
                                            [soughtName](const KnownFile& entry) { return std::strcmp(entry.path, soughtName) == 0; });
    if (matchingEntry == manifestEntries.end()) return nullptr;
    return &*matchingEntry;
}

// a manifest path ('/' separated, UTF-8) below the install folder
fs::path InstalledPath(const fs::path& data, const char* path)
{
    return data / fs::path(std::u8string((const char8_t*)path));
}

// Which supported release is installed in the data folder. Gives null when it holds none, and
// in that case fills in problem with the reason.
const GameRelease* InstalledRelease(const fs::path& data, std::string& problem)
{
    std::string id = Release_InstalledId(data);
    if (const GameRelease* rel = Release_Find(id)) return rel;
    if (id.empty())
        problem = "there is no sys/boot.bin";
    else
        problem = "this build does not support the installed game " + id + " (it supports: " + Game_SupportedList() + ")";
    return nullptr;
}
}   // namespace

DataStatus Install_QuickCheck(const fs::path& data, std::string& problem)
{
    std::error_code ec;
    // a small console's game: its file, which its ID names by its contents
    if (const std::string id = Release_InstalledId(data); Rom_IsId(id))
    {
        bool missing = false;
        if (Rom_CheckInstall(data, id, missing, problem)) return DataStatus::Ok;
        return missing ? DataStatus::Missing : DataStatus::Corrupt;
    }
    // another core's game (Xbox, Xbox 360): its executable instead of main.dol
    const GameRelease* ext = Release_Find(Release_InstalledId(data));
    bool external = ext && Game_IsExternal(ext->gameInfo);
    const char* exe = external ? (strcmp(ext->gameInfo->core, "core_xbox") == 0 ? "default.xbe" : "default.xex")
                               : "sys/main.dol";
    if (!fs::exists(data / exe, ec))
    {
        // (not installed, for every core: an Xbox game's folder without its executable used to
        // read as damaged, so picking an Xbox game that wasn't installed yet offered a
        // "reinstall" with the old one-game program's message box first)
        problem = "this folder has no installed game data in it; the game has to be installed first";
        return DataStatus::Missing;
    }
    const GameRelease* rel = InstalledRelease(data, problem);
    if (!rel) return DataStatus::Corrupt;
    // another revision of the disc: the same game ID, a different sys/boot.bin (it holds the
    // revision, byte 7). Told apart first, so its other file sizes don't read as damage.
    if (const KnownFile* boot = Find(*rel, "sys/boot.bin"))
    {
        std::string hex;
        if (FileDigestWithProgress(data / "sys" / "boot.bin", hex, nullptr) && hex != boot->sha1)
        {
            int revision = -1;
            if (FILE* f = _wfopen((data / "sys" / "boot.bin").c_str(), L"rb"))
            {
                uint8_t b[8] = {};
                if (fread(b, 1, 8, f) == 8) revision = b[7];
                fclose(f);
            }
            problem = std::string("the installed ") + rel->name + " disc (" + rel->gameId + ") is " +
                      (revision >= 0 ? "revision " + std::to_string(revision) : std::string("a different version")) +
                      ", and RecompArch so far supports only a different revision";
            return DataStatus::OtherVersion;
        }
    }
    // every file of the manifest must be there with its size (cheap: no reading)
    size_t bad = 0;
    for (const KnownFile& k : std::span(rel->files, rel->fileCount))
    {
        std::error_code sizeError;
        uintmax_t size = fs::file_size(InstalledPath(data, k.path), sizeError);
        if (!sizeError && size == k.size) continue;
        if (bad++ == 0) problem = std::string(k.path) + (sizeError ? " is not there" : " does not have the expected size");
    }
    if (bad > 1) problem += std::format(", plus {} other file(s)", bad - 1);
    if (bad) return DataStatus::Corrupt;
    // a release without a file manifest yet (a game being added) can't be checked further
    if (rel->fileCount == 0) return DataStatus::Ok;
    // The executable has to hash to exactly the value in the manifest. The recompiled code was
    // generated from that single file, so a different build or revision of it won't match it.
    std::string hex;
    const KnownFile* dol = Find(*rel, exe);
    if (!FileDigestWithProgress(data / exe, hex, nullptr) || !dol || hex != dol->sha1)
    {
        problem = std::string(exe) + " is not the file the " + rel->name +
                  " release expects, so the recompiled program cannot run with it";
        return DataStatus::Corrupt;
    }
    return DataStatus::Ok;
}

DataStatus Install_FullCheck(const fs::path& data, VerifyProgress& progress, std::string& problem)
{
    // a small console's disc or game folder: its own list of files, once they are all there
    if (!RomSet_MainOf(data).empty())
    {
        if (const DataStatus quick = Install_QuickCheck(data, problem); quick != DataStatus::Ok) return quick;
        return RomSet_FullCheck(data, progress.done, progress.total, progress.cancel, problem) ? DataStatus::Ok : DataStatus::Corrupt;
    }
    // a small console's game: its one file, read through whatever the quick check knows about it
    if (const std::string id = Release_InstalledId(data); Rom_IsId(id))
    {
        std::error_code ec;
        const uint64_t size = fs::file_size(data / kRetroGameFile, ec);
        progress.total = ec ? 0 : size;
        progress.done = 0;
        bool missing = false;
        const RomFullCheck full{ progress.done, progress.cancel };
        if (Rom_CheckInstall(data, id, missing, problem, &full)) return DataStatus::Ok;
        if (progress.cancel) return problem.clear(), DataStatus::Ok;   // (stopped: nothing was found so far)
        return missing ? DataStatus::Missing : DataStatus::Corrupt;
    }
    // the quick check first: nothing to hash if it already failed
    DataStatus quick = Install_QuickCheck(data, problem);
    if (quick != DataStatus::Ok) return quick;
    const GameRelease* rel = InstalledRelease(data, problem);
    if (!rel) return DataStatus::Corrupt;
    std::span<const KnownFile> files(rel->files, rel->fileCount);
    uint64_t total = 0;
    for (const KnownFile& k : files) total += k.size;
    progress.total = total;
    progress.done = 0;
    // hash every file and compare it with the manifest
    size_t bad = 0;
    for (const KnownFile& k : files)
    {
        std::string hex;
        bool hashed = FileDigestWithProgress(InstalledPath(data, k.path), hex, &progress);
        if (!hashed && progress.cancel) break;   // stopped: report what was found so far
        if (!hashed) hex.clear();                // unreadable: counts as wrong
        if (hex == k.sha1) continue;
        if (bad++ == 0) problem = std::string(k.path) + " has unexpected contents";
    }
    if (bad > 1) problem += std::format(", plus {} other file(s)", bad - 1);
    return bad ? DataStatus::Corrupt : DataStatus::Ok;
}

namespace
{
// Files that hold code or say which version the disc is: the system files, executables and
// code modules (Super Paper Mario's are files/rel/*.bin)
bool IsCodeFile(const std::string& path)
{
    std::string low = path;
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (low.rfind("sys/", 0) == 0) return true;
    if (low.find("/rel/") != std::string::npos) return true;
    for (const char* ext : { ".dol", ".rel", ".rso", ".sel", ".elf", ".xbe", ".xex" })
        if (low.size() > strlen(ext) && low.compare(low.size() - strlen(ext), strlen(ext), ext) == 0) return true;
    return false;
}
}   // namespace

std::string Install_Fingerprint(const fs::path& data)
{
    std::error_code ec;
    if (data.empty() || !fs::exists(data / "sys" / "boot.bin", ec)) return {};
    std::string out;
    // sys/boot.bin: game ID (0-5), disc number (6), revision (7), title (0x20, 64 bytes)
    uint8_t boot[0x60] = {};
    if (FILE* f = _wfopen((data / "sys" / "boot.bin").c_str(), L"rb"))
    {
        size_t n = fread(boot, 1, sizeof(boot), f);
        (void)n;
        fclose(f);
    }
    std::string id((const char*)boot, strnlen((const char*)boot, 6));
    std::string title((const char*)boot + 0x20, strnlen((const char*)boot + 0x20, 0x40));
    for (char& c : title)
        if ((unsigned char)c < 0x20 || (unsigned char)c > 0x7e) c = '?';
    out += std::format("Game ID       {}\nDisc number   {}\nRevision      {}\nName          {}\n", id, boot[6] + 1, boot[7], title);
    const GameRelease* rel = Release_Find(id);   // the supported release with that game ID, if any
    std::map<std::string, const KnownFile*> known;
    if (rel)
        for (auto& k : std::span(rel->files, rel->fileCount)) known[k.path] = &k;
    if (!rel)
        out += "Supported     no - this game is not on the supported list\n";
    else if (known.empty())
        out += std::format("Supported     cannot tell - there is no file list for {} {} yet\n", rel->gameId, rel->name);
    else
    {
        std::string hex;
        const KnownFile* b = Find(*rel, "sys/boot.bin");
        bool same = b && FileDigestWithProgress(data / "sys" / "boot.bin", hex, nullptr) && hex == b->sha1;
        out += same ? std::format("Supported     yes - matches the {} release\n", rel->name)
                    : std::format("Supported     no - boot.bin is from a different revision than the {} release\n", rel->name);
    }

    // every installed file (paths relative to the install, '/'), for the code files and the
    // comparison by size
    std::map<std::string, uint64_t> installed;
    for (auto it = fs::recursive_directory_iterator(data, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
    {
        if (!it->is_regular_file(ec)) continue;
        auto u = fs::relative(it->path(), data, ec).generic_u8string();
        installed[std::string(u.begin(), u.end())] = it->file_size(ec);
    }
    out += "\nCode files with size and SHA-1 (the supported release's values follow where they differ):\n";
    for (auto& [path, size] : installed)
    {
        if (!IsCodeFile(path)) continue;
        std::string hex = "(larger than 64 MB, no hash taken)";
        if (size <= (64u << 20) && !FileDigestWithProgress(data / fs::path(std::u8string((const char8_t*)path.c_str())), hex, nullptr))
            hex = "(unreadable)";
        auto k = known.find(path);
        std::string vs = known.empty() ? ""
                         : k == known.end()
                             ? "   absent from the supported release"
                             : (k->second->size == size && hex == k->second->sha1)
                                   ? "   matches"
                                   : std::format("   expected {} {}", k->second->size, k->second->sha1);
        out += std::format("  {}  {}  {}{}\n", path, size, hex, vs);
    }
    if (!known.empty())
    {
        // the rest by size only (hashing every file would read the whole disc)
        int same = 0;
        std::vector<std::string> differ, missing, extra;
        for (auto& [path, k] : known)
        {
            auto it = installed.find(path);
            if (it == installed.end()) missing.push_back(path);
            else if (it->second != k->size) differ.push_back(std::format("{} ({} -> {})", path, k->size, it->second));
            else same++;
        }
        for (auto& [path, size] : installed)
            // (the installer's own notes about the disc image, disc/, aren't the game's)
            if (!known.count(path) && path != kReleaseMarker && path.rfind("disc/", 0) != 0) extra.push_back(std::format("{} ({})", path, size));
        out += std::format("\nSize comparison of every file with the supported release's list: {} match, {} differ, "
                           "{} absent, {} extra\n", same, differ.size(), missing.size(), extra.size());
        auto list = [&](const char* what, const std::vector<std::string>& v) {
            if (v.empty()) return;
            out += std::format("  {}:\n", what);
            for (size_t i = 0; i < v.size() && i < 100; i++) out += "    " + v[i] + "\n";
            if (v.size() > 100) out += std::format("    ... {} not shown\n", v.size() - 100);
        };
        list("size differs (expected -> installed)", differ);
        list("absent", missing);
        list("extra, unknown to the supported release", extra);
    }
    return out;
}
